// SPDX-License-Identifier: Apache-2.0
// Provenance: see call_keeper.h. No GPL-3.0 sources.
#include "svc/modem/call_keeper.h"

#include "acl_config.h"
#include "log/log.h"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if ACL_HAVE_MODEM
#include <sdbus-c++/sdbus-c++.h>
#endif

extern char** environ;

namespace acl::modem {
namespace {

constexpr std::string_view kTag = "svc.call";

// The write end of the running keeper's stdin, or -1. It is closed to hang up,
// as it is when this process ends.
std::mutex g_mu;
int g_keeper = -1;
bool g_running = false;

#if ACL_HAVE_MODEM

constexpr const char* kService = "org.freedesktop.ModemManager1";
constexpr const char* kRoot = "/org/freedesktop/ModemManager1";
constexpr const char* kVoice = "org.freedesktop.ModemManager1.Modem.Voice";
constexpr const char* kCall = "org.freedesktop.ModemManager1.Call";
constexpr const char* kProperties = "org.freedesktop.DBus.Properties";
constexpr std::int32_t kRingingIn = 3;   // MMCallState
constexpr std::int32_t kTerminated = 7;  // MMCallState
// In the number's place on stdin: the call that rings is to be answered.
constexpr std::string_view kAnswer = "answer";
constexpr std::int32_t kUnsure = -1;  // none of its own
constexpr std::chrono::seconds kTimeout{5};
constexpr std::chrono::seconds kStartTimeout{120};
constexpr int kLookMs = 500;  // how often the call's state is asked for
constexpr int kMaxLost = 10;  // times that the system bus was not there
constexpr const char* kDesktop = "org.freedesktop.Notifications";
constexpr const char* kDesktopPath = "/org/freedesktop/Notifications";
constexpr const char* kHangUp = "hangup";

using Props = std::map<std::string, sdbus::Variant>;

volatile std::sig_atomic_t g_stop = 0;

class Keeper {
 public:
  Keeper(std::string number, std::string label)
      : answer_(number == kAnswer),
        number_(answer_ ? std::string{} : std::move(number)),
        label_(std::move(label)),
        summary_(answer_ ? "In a call" : "Calling " + number_) {}

  int run() {
    wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_ < 0)
      return 1;
    try {
      conn_ = sdbus::createSystemBusConnection();
      if (!find_modem())
        return 1;
      // First the button, then the call: without the one there is not to be the
      // other.
      if (!find_desktop()) {
        log::w(kTag, "no call: the desktop shows no notification with buttons");
        return 1;
      }
      if (!show(summary_)) {
        log::w(kTag, "no call: its notification was not shown");
        return 1;
      }
      if (app_gone() || hang_up_) {
        hide();
        return 1;
      }
      const sdbus::ServiceName service{kService};
      if (answer_) {
        // The caller may have given up meanwhile: then this fails.
        sdbus::createProxy(*conn_, service, call_)
            ->callMethod("Accept")
            .onInterface(sdbus::InterfaceName{kCall})
            .withTimeout(kTimeout);
        start_ = Start::kDone;
      } else {
        sdbus::createProxy(*conn_, service, modem_)
            ->callMethod("CreateCall")
            .onInterface(sdbus::InterfaceName{kVoice})
            .withTimeout(kTimeout)
            .withArguments(Props{{"number", sdbus::Variant{number_}}})
            .storeResultsTo(call_);
      }
    } catch (const sdbus::Error& e) {
      // Its name alone: the message of one can quote the number.
      const std::string name = e.getName();
      log::w(kTag, "no call ({})", name);
      // ModemManager lets only the user at the seat make or take a call.
      failed(name.ends_with(".Unauthorized")
                 ? "The call was not allowed: this session may not use the "
                   "phone"
                 : nullptr);
      return 1;
    }
    if (answer_) {
      log::i(kTag, "a call is answered");
    } else {
      // Start can wait for the network, and the button has to work meanwhile.
      std::thread([this] { start(); }).detach();
      log::i(kTag, "a call is made");
    }
    const bool made = keep();
    if (made)
      hide();
    else
      failed();
    log::i(kTag, "the call is over");
    return made ? 0 : 1;
  }

 private:
  enum class Start { kWaiting, kDone, kFailed };

  bool find_modem() {
    std::map<sdbus::ObjectPath, std::map<std::string, Props>> objects;
    sdbus::createProxy(*conn_, sdbus::ServiceName{kService},
                       sdbus::ObjectPath{kRoot})
        ->callMethod("GetManagedObjects")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
        .withTimeout(kTimeout)
        .storeResultsTo(objects);
    for (const auto& [path, ifaces] : objects) {
      const auto voice = ifaces.find(kVoice);
      if (voice == ifaces.end())
        continue;
      const auto calls = voice->second.find("Calls");
      if (calls != voice->second.end()) {
        for (const auto& c :
             calls->second.get<std::vector<sdbus::ObjectPath>>()) {
          const std::int32_t s = state(c).value_or(kTerminated);
          if (s == kTerminated)
            continue;
          // To answer: the one that rings, and no other beside it.
          if (answer_ && s == kRingingIn && call_.empty()) {
            call_ = c;
            continue;
          }
          log::w(kTag, "no call: there is one already");
          return false;
        }
      }
      if (answer_ && call_.empty())
        continue;
      modem_ = path;
      return true;
    }
    if (answer_)
      log::w(kTag, "no call: none rings");
    else
      log::w(kTag, "no call: no modem that makes calls");
    return false;
  }

  void start() {
    Start got = Start::kFailed;
    try {
      const auto conn = sdbus::createSystemBusConnection();
      sdbus::createProxy(*conn, sdbus::ServiceName{kService}, call_)
          ->callMethod("Start")
          .onInterface(sdbus::InterfaceName{kCall})
          .withTimeout(kStartTimeout);
      got = Start::kDone;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "the call was not started ({})", std::string{e.getName()});
    }
    start_ = got;
    wake();
  }

  // Until the call is over. False for one that could not be made.
  bool keep() {
    while (true) {
      pollfd fds[] = {{wake_, POLLIN, 0},
                      {desktop_fd(), POLLIN, 0},  // left out where it is -1
                      {STDIN_FILENO, POLLIN, 0}};
      // With the app gone stdin stays readable, so it is left out.
      sigset_t none;
      sigemptyset(&none);
      const timespec wait{0, kLookMs * 1000000L};
      listen();
      ::ppoll(fds, hang_up_ ? 2 : 3, &wait, &none);
      std::uint64_t n = 0;
      (void)!::read(wake_, &n, sizeof n);
      listen();
      const bool is_over = over();
      if (start_ == Start::kFailed && !hang_up_) {
        if (is_over)
          forget();
        if (is_over || end())  // it may have gone out all the same
          return false;
        hang_up_ = true;
      }
      if (is_over) {
        forget();
        return true;
      }
      if (g_stop != 0 || (!hang_up_ && app_gone()))
        hang_up_ = true;
      if (hang_up_) {
        if (end())
          return true;
        // Keep at it, and let the user know.
        show("The call could not be ended yet");
        std::this_thread::sleep_for(std::chrono::seconds(2));
        continue;
      }
      if (closed_ && !show(summary_)) {
        log::w(kTag, "its notification is gone; the call is ended");
        hang_up_ = true;
      }
    }
  }

  // The app's process closed the pipe, or ended.
  static bool app_gone() {
    pollfd p{STDIN_FILENO, POLLIN, 0};
    if (::poll(&p, 1, 0) <= 0)
      return false;
    char c[16];
    const ssize_t n = ::read(STDIN_FILENO, c, sizeof c);
    return n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN);
  }

  // The call's state; nothing where ModemManager has no such call, or is gone.
  std::optional<std::int32_t> state(const sdbus::ObjectPath& call) {
    try {
      sdbus::Variant v;
      sdbus::createProxy(*conn_, sdbus::ServiceName{kService}, call)
          ->callMethod("Get")
          .onInterface(sdbus::InterfaceName{kProperties})
          .withTimeout(kTimeout)
          .withArguments(std::string{kCall}, std::string{"State"})
          .storeResultsTo(v);
      return v.get<std::int32_t>();
    } catch (const sdbus::Error& e) {
      const std::string name = e.getName();
      for (const char* gone :
           {"UnknownObject", "UnknownMethod", "UnknownInterface",
            "ServiceUnknown", "NameHasNoOwner"}) {
        if (name == std::string{"org.freedesktop.DBus.Error."} + gone)
          return std::nullopt;
      }
      if (!bus_there())
        return std::nullopt;
      return kUnsure;  // no answer, so the call may go on
    }
  }

  // Is there a system bus to ask? One that went is tried again, a few times:
  // without it nothing can be done for the call, and this is not to run on.
  bool bus_there() {
    try {
      sdbus::createProxy(*conn_, sdbus::ServiceName{"org.freedesktop.DBus"},
                         sdbus::ObjectPath{"/org/freedesktop/DBus"})
          ->callMethod("GetId")
          .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus"})
          .withTimeout(kTimeout);
      lost_ = 0;
      return true;
    } catch (const sdbus::Error&) {
    }
    try {
      conn_ = sdbus::createSystemBusConnection();
      lost_ = 0;
      return true;
    } catch (const sdbus::Error&) {
      if (++lost_ < kMaxLost)
        return true;
    }
    log::w(kTag, "the system bus is gone; the call cannot be followed");
    return false;
  }

  bool over() { return state(call_).value_or(kTerminated) == kTerminated; }

  // Deleting a call hangs it up as well, so one of the two is enough.
  bool end() {
    const sdbus::ServiceName service{kService};
    try {
      sdbus::createProxy(*conn_, service, call_)
          ->callMethod("Hangup")
          .onInterface(sdbus::InterfaceName{kCall})
          .withTimeout(kTimeout);
    } catch (const sdbus::Error& e) {
      log::w(kTag, "hanging up: {}", std::string{e.getName()});
    }
    try {
      sdbus::createProxy(*conn_, service, modem_)
          ->callMethod("DeleteCall")
          .onInterface(sdbus::InterfaceName{kVoice})
          .withTimeout(kTimeout)
          .withArguments(call_);
    } catch (const sdbus::Error& e) {
      log::w(kTag, "removing the call: {}", std::string{e.getName()});
    }
    return over();
  }

  // A call that is over stays in ModemManager's list, with its number.
  void forget() {
    try {
      sdbus::createProxy(*conn_, sdbus::ServiceName{kService}, modem_)
          ->callMethod("DeleteCall")
          .onInterface(sdbus::InterfaceName{kVoice})
          .withTimeout(kTimeout)
          .withArguments(call_);
    } catch (const sdbus::Error&) {
      // ModemManager removed it, or is gone
    }
  }

  // The desktop's notifications, on a connection that this thread attends to
  // itself: one with a thread of its own ends the process when its bus goes, as
  // it does when the user logs out, and the call would go on.
  bool find_desktop() {
    try {
      desk_ = sdbus::createSessionBusConnection();
      desktop_ = sdbus::createProxy(*desk_, sdbus::ServiceName{kDesktop},
                                    sdbus::ObjectPath{kDesktopPath});
      desktop_->uponSignal("ActionInvoked")
          .onInterface(sdbus::InterfaceName{kDesktop})
          .call([this](const std::uint32_t id, const std::string& key) {
            if (id == shown_ && key == kHangUp)
              hang_up_ = true;
          });
      desktop_->uponSignal("NotificationClosed")
          .onInterface(sdbus::InterfaceName{kDesktop})
          .call([this](const std::uint32_t id, const std::uint32_t) {
            if (id == shown_)
              closed_ = true;  // the user cleared it: it is shown again
          });
      std::vector<std::string> can;
      desktop_->callMethod("GetCapabilities")
          .onInterface(sdbus::InterfaceName{kDesktop})
          .withTimeout(kTimeout)
          .storeResultsTo(can);
      return std::find(can.begin(), can.end(), "actions") != can.end();
    } catch (const sdbus::Error&) {
      return false;
    }
  }

  // What the desktop has said. Without it there is no button, so the call ends.
  void listen() {
    if (!desk_)
      return;
    try {
      while (desk_->processPendingEvent()) {
      }
    } catch (const sdbus::Error&) {
      log::w(kTag, "the desktop is gone; the call is ended");
      desktop_.reset();
      desk_.reset();
      hang_up_ = true;
    }
  }

  int desktop_fd() {
    try {
      return desk_ ? desk_->getEventLoopPollData().fd : -1;
    } catch (const sdbus::Error&) {
      return -1;  // listen() sees to it
    }
  }

  // A notification that stays until it is closed, with the button, or a plain
  // one. It takes the place of the one before.
  bool show(const std::string& summary, bool button = true) {
    closed_ = false;
    if (!desktop_)
      return false;
    std::vector<std::string> actions;
    std::map<std::string, sdbus::Variant> hints;
    if (button) {
      actions = {kHangUp, "Hang up"};
      hints.emplace("resident", sdbus::Variant{true});
      hints.emplace("urgency", sdbus::Variant{std::uint8_t{2}});  // critical
    }
    std::uint32_t id = 0;
    try {
      desktop_->callMethod("Notify")
          .onInterface(sdbus::InterfaceName{kDesktop})
          .withTimeout(kTimeout)
          .withArguments(label_, shown_, std::string{} /*icon*/, summary,
                         std::string{} /*body*/, actions, hints,
                         std::int32_t{button ? 0 : -1} /*never, or default*/)
          .storeResultsTo(id);
    } catch (const sdbus::Error& e) {
      log::w(kTag, "its notification: {}", std::string{e.getName()});
    }
    if (id != 0)
      shown_ = id;
    return id != 0;
  }

  void hide() {
    if (shown_ == 0 || !desktop_)
      return;
    try {
      desktop_->callMethod("CloseNotification")
          .onInterface(sdbus::InterfaceName{kDesktop})
          .withTimeout(kTimeout)
          .withArguments(shown_);
    } catch (const sdbus::Error&) {
      // gone with the desktop
    }
  }

  void failed(const char* why = nullptr) {
    if (shown_ != 0)
      show(why != nullptr ? why : "The call was not made", false);
  }

  void wake() {
    const std::uint64_t one = 1;
    (void)!::write(wake_, &one, sizeof one);
  }

  const bool answer_;
  const std::string number_, label_, summary_;
  int wake_ = -1;
  int lost_ = 0;
  std::unique_ptr<sdbus::IConnection> conn_;
  std::unique_ptr<sdbus::IConnection> desk_;
  std::unique_ptr<sdbus::IProxy> desktop_;
  sdbus::ObjectPath modem_, call_;
  std::uint32_t shown_ = 0;
  bool hang_up_ = false, closed_ = false;
  std::atomic<Start> start_{Start::kWaiting};
};

bool read_line(std::string& out) {
  char c = 0;
  while (out.size() < 256) {
    const ssize_t n = ::read(STDIN_FILENO, &c, 1);
    if (n < 0 && errno == EINTR)
      continue;
    if (n != 1)
      return false;
    if (c == '\n')
      return true;
    out.push_back(c);
  }
  return false;
}

#endif  // ACL_HAVE_MODEM

}  // namespace

int run_call_keeper() {
#if ACL_HAVE_MODEM
  // Taken only where the call is waited on; no thread made later gets them.
  sigset_t stops;
  sigemptyset(&stops);
  for (const int s : {SIGTERM, SIGINT, SIGHUP}) {
    sigaddset(&stops, s);
    struct sigaction sa{};
    sa.sa_handler = [](int) { g_stop = 1; };
    ::sigaction(s, &sa, nullptr);
  }
  ::sigprocmask(SIG_BLOCK, &stops, nullptr);
  ::signal(SIGPIPE, SIG_IGN);
  std::string number, label;
  if (!read_line(number) || !read_line(label) || number.empty() ||
      (number != kAnswer &&
       number.find_first_not_of("+0123456789") != std::string::npos)) {
    log::w(kTag, "no call: no number on stdin");
    return 2;
  }
  // Its threads may still wait for an answer when it is done, so nothing is
  // taken down.
  auto* const keeper = new Keeper(std::move(number), std::move(label));
  const int status = keeper->run();
  std::_Exit(status);
#else
  return 1;
#endif
}

bool start_call(const std::string& number, const std::string& label) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_running)
    return false;
  std::error_code ec;
  const std::string self =
      std::filesystem::read_symlink("/proc/self/exe", ec).string();
  int fds[2];
  if (ec || self.empty() || ::pipe2(fds, O_CLOEXEC) != 0)
    return false;
  std::string first = label;
  std::replace(first.begin(), first.end(), '\n', ' ');
  first.resize(std::min<std::size_t>(first.size(), 200));
  first = number + "\n" + first + "\n";

  posix_spawn_file_actions_t fa;
  posix_spawnattr_t attr;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fds[0], STDIN_FILENO);
  posix_spawnattr_init(&attr);
  // In a session of its own: what ends the app is not to end this first.
  sigset_t none, defaults;
  sigemptyset(&none);
  sigfillset(&defaults);
  posix_spawnattr_setsigmask(&attr, &none);
  posix_spawnattr_setsigdefault(&attr, &defaults);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK |
                                      POSIX_SPAWN_SETSIGDEF);
  char command[] = "call-keeper";
  std::string name = self;
  char* const argv[] = {name.data(), command, nullptr};
  pid_t pid = -1;
  const int err = ::posix_spawn(&pid, self.c_str(), &fa, &attr, argv, environ);
  posix_spawnattr_destroy(&attr);
  posix_spawn_file_actions_destroy(&fa);
  ::close(fds[0]);
  // A pipe holds this much at once, so it does not wait.
  if (err != 0 || ::write(fds[1], first.data(), first.size()) !=
                      static_cast<ssize_t>(first.size())) {
    log::w(kTag, "no call: its process was not started ({})",
           std::strerror(err));
    ::close(fds[1]);
    if (err == 0)
      ::waitpid(pid, nullptr, 0);
    return false;
  }
  g_keeper = fds[1];
  g_running = true;
  std::thread([pid] {
    while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
    std::lock_guard<std::mutex> done(g_mu);
    if (g_keeper >= 0)
      ::close(g_keeper);
    g_keeper = -1;
    g_running = false;
  }).detach();
  return true;
}

bool end_call() {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_keeper < 0)
    return false;
  ::close(g_keeper);
  g_keeper = -1;
  return true;
}

}  // namespace acl::modem
