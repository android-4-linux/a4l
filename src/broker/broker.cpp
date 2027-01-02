// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155); unix(7), SCM_RIGHTS, SO_PEERCRED,
// poll(2), posix_spawn(3). No GPL-3.0 sources.
#include "broker/broker.h"
#include "broker/bus_name.h"
#include "broker/installed.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "broker/account_owners.h"
#include "broker/launch.h"
#include "broker/refresh.h"
#include "broker/sms_keeper.h"
#include "broker/uid_registry.h"
#include "log/log.h"
#include "pkg/apk.h"
#include "pkg/manifest.h"
#include "svc/notify/notify_backend.h"

// At global scope: declared in the unnamed namespace below it has internal
// linkage to GCC, which then looks for a variable of that name there.
extern "C" char** environ;

namespace acl::broker {
namespace {

constexpr const char* kTag = "acl.broker";
constexpr std::size_t kMaxApps = 256;
constexpr std::size_t kMaxNamesPerApp = 256;
// Register carries a launch record (launch.h); the rest are small.
constexpr std::size_t kMaxDatagram = 64 * 1024;
// Lookups that may wait on one app being started.
constexpr std::size_t kMaxWaiters = 64;

using Clock = std::chrono::steady_clock;

// ── Messages ───────────────────────────────────────────────────────────────

struct Writer {
  std::vector<std::uint8_t> b;
  Writer() { u32(kFrame); }
  Writer& u32(std::uint32_t v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    b.insert(b.end(), p, p + 4);
    return *this;
  }
  Writer& u64(std::uint64_t v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    b.insert(b.end(), p, p + 8);
    return *this;
  }
  Writer& str(std::string_view s) {
    u32(static_cast<std::uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
    return *this;
  }
};

struct Reader {
  const std::uint8_t* p;
  std::size_t n;
  bool ok = true;
  bool u32(std::uint32_t& v) { return take(&v, 4); }
  bool u64(std::uint64_t& v) { return take(&v, 8); }
  bool str(std::string& s, std::size_t max) {
    std::uint32_t len;
    if (!u32(len) || len > max || len > n)
      return ok = false;
    s.assign(reinterpret_cast<const char*>(p), len);
    p += len;
    n -= len;
    return true;
  }
  bool strs(std::vector<std::string>& out, std::size_t max_count) {
    std::uint32_t count;
    if (!u32(count) || count > max_count)
      return ok = false;
    out.resize(count);
    for (std::string& s : out) {
      if (!str(s, kMaxLaunchString))
        return false;
    }
    return true;
  }
  bool take(void* out, std::size_t k) {
    if (!ok || n < k)
      return ok = false;
    std::memcpy(out, p, k);
    p += k;
    n -= k;
    return true;
  }
};

// Sends without blocking: an app that does not read its connection is
// dropped, not waited for. `fd`, when >= 0, goes along as SCM_RIGHTS.
bool send_to(int sock, const Writer& w, int fd = -1) {
  iovec iov{const_cast<std::uint8_t*>(w.b.data()), w.b.size()};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  alignas(cmsghdr) std::uint8_t control[CMSG_SPACE(sizeof(int))];
  if (fd >= 0) {
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(c), &fd, sizeof fd);
  }
  for (;;) {
    if (::sendmsg(sock, &msg, MSG_NOSIGNAL | MSG_DONTWAIT) >= 0)
      return true;
    if (errno != EINTR)
      return false;
  }
}

// Whether the other end is closed, whatever is still to be read.
bool hung_up(int sock) {
  pollfd p{sock, POLLRDHUP, 0};
  return ::poll(&p, 1, 0) > 0 &&
         (p.revents & (POLLHUP | POLLRDHUP | POLLERR)) != 0;
}

// ── The broker ─────────────────────────────────────────────────────────────

struct App {
  int fd = -1;
  std::uint32_t id = 0;
  std::uint32_t pid = 0;
  std::uint32_t uid = 0;  // 0 until it registers
  std::string package;
  std::string process;  // its full process name: the package, or "<package>:x"
  std::set<std::string> names;
};

// An app the broker started, not registered yet, and the lookups that wait
// on it: (asking app's id, request).
// What another app is told of a package (FindPackage), read from its recorded
// APK, and which file that was: read again only when the file changes.
struct PackageFacts {
  dev_t dev = 0;
  ino_t ino = 0;
  off_t size = 0;
  std::int64_t mtime_ns = 0;
  bool is_package = false;  // the APK's manifest names the package asked for
  std::uint32_t version_code = 0;
  std::string version_name;
  std::uint32_t min_sdk = 0;
  std::uint32_t target_sdk = 0;
};

struct Start {
  pid_t pid = -1;
  Clock::time_point deadline;
  bool show = false;  // Open asked for it: sent Show when it registers
  std::string link;   // ...with this link, the last one asked for
  std::vector<std::pair<std::uint32_t, std::uint64_t>> waiters;
};

class Broker {
 public:
  Broker(int listen_fd,
         UidRegistry& uids,
         AccountOwners& owners,
         const LaunchRecords& records,
         std::string socket_path,
         std::string packages_dir,
         long idle_exit_ms)
      : listen_(listen_fd),
        uids_(uids),
        owners_(owners),
        records_(records),
        socket_path_(std::move(socket_path)),
        packages_dir_(std::move(packages_dir)),
        idle_exit_ms_(idle_exit_ms),
        buf_(kMaxDatagram) {}

  // The broker's name on the session bus, served from this loop.
  void hold(std::unique_ptr<BusName> bus) { bus_ = std::move(bus); }

  // Asked when the idle time is up: true keeps the broker, for work of its
  // own that no connection shows (the SMS it keeps for an app that does not
  // run). Asked once each time the broker goes idle, not on a timer.
  void stay_when(std::function<bool()> stay) { stay_ = std::move(stay); }

  // True when it left because nothing was connected for the idle time; false
  // when poll failed.
  bool loop() {
    Clock::time_point idle_since = Clock::now();
    bool busy = false;
    bool staying = false;  // idle, and kept by stay_: no timer runs
    for (;;) {
      // Idle: no connection, no app on its way, nothing being deleted. An
      // app is connected for as long as it runs. A connection that waits in
      // the queue is served first: the broker does not leave under it.
      long idle_left = -1;
      if (idle_exit_ms_ > 0) {
        const auto now = Clock::now();
        if (!apps_.empty() || !starting_.empty() || !removers_.empty()) {
          // No timer while there is work: an app that goes wakes the poll,
          // and the idle time is counted from then. A broker with apps
          // connected is not woken to find that it is not idle.
          busy = true;
        } else {
          if (busy) {
            idle_since = now;
            staying = false;
          }
          busy = false;
          if (!staying) {
            idle_left = idle_exit_ms_ -
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            now - idle_since)
                            .count();
            if (idle_left <= 0) {
              pollfd waiting{listen_, POLLIN, 0};
              if (::poll(&waiting, 1, 0) > 0) {
                idle_since = now;
                idle_left = idle_exit_ms_;
              } else if (stay_ && stay_()) {
                // Waits in poll with no timeout from here: a broker that
                // stays must not be woken to ask again.
                log::i(kTag,
                       "no app for {} s: staying, to keep the SMS that come "
                       "for the default SMS app",
                       idle_exit_ms_ / 1000);
                staying = true;
                idle_left = -1;
              } else {
                return true;
              }
            }
          }
        }
      }
      std::vector<pollfd> fds;
      fds.push_back({listen_, POLLIN, 0});
      std::vector<std::uint32_t> ids;
      for (const auto& [id, app] : apps_) {
        fds.push_back({app.fd, POLLIN, 0});
        ids.push_back(id);
      }
      // While an app is being started, wake at least once a second: for its
      // deadline, and for its end, should SIGCHLD come just before poll.
      const std::size_t sockets = fds.size();
      if (bus_)
        bus_->add_poll(fds);
      // A second at most while an app is on its way or a delete runs: their
      // ends come by SIGCHLD, which may land just before the poll.
      int timeout = starting_.empty() && removers_.empty() ? -1 : 1000;
      if (idle_left > 0 && (timeout < 0 || idle_left < timeout))
        timeout = static_cast<int>(std::min(idle_left, 60'000L));
      if (::poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR) {
        log::e(kTag, "poll: {}", std::strerror(errno));
        return false;
      }
      reap();
      expire();
      if ((fds[0].revents & POLLIN) != 0)
        accept_one();
      for (std::size_t i = 1; i < sockets; ++i) {
        if (fds[i].revents != 0 && apps_.count(ids[i - 1]) != 0)
          read_one(ids[i - 1]);
      }
      // A bus that went away takes the name with it; the socket is served on.
      if (bus_ && !bus_->process())
        bus_.reset();
    }
  }

 private:
  void accept_one() {
    const int fd = ::accept4(listen_, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0)
      return;
    ucred cred{};
    socklen_t len = sizeof cred;
    if (apps_.size() >= kMaxApps ||
        ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 ||
        cred.uid != ::getuid()) {
      // Another user's process cannot reach the socket (its directory is
      // 0700); this is for a kernel that lets it anyway.
      ::close(fd);
      return;
    }
    App app;
    app.fd = fd;
    app.id = next_id_++;
    app.pid = static_cast<std::uint32_t>(cred.pid);
    apps_.emplace(app.id, std::move(app));
  }

  void read_one(std::uint32_t id) {
    App& app = apps_.at(id);
    std::uint8_t* buf = buf_.data();
    alignas(cmsghdr) std::uint8_t control[CMSG_SPACE(sizeof(int) * 8)];
    iovec iov{buf, buf_.size()};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    ssize_t got;
    do {
      got = ::recvmsg(app.fd, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    } while (got < 0 && errno == EINTR);
    if (got < 0 && errno == EAGAIN)
      return;
    // An app sends the broker no descriptors.
    bool sent_fds = false;
    for (cmsghdr* c = got > 0 ? CMSG_FIRSTHDR(&msg) : nullptr; c != nullptr;
         c = CMSG_NXTHDR(&msg, c)) {
      if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
        continue;
      const std::size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      for (std::size_t i = 0; i < k; ++i) {
        int fd;
        std::memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
        ::close(fd);
      }
      sent_fds = true;
    }
    if (got <= 0 || sent_fds ||
        (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 ||
        !handle(app, buf, static_cast<std::size_t>(got))) {
      drop(id);
    }
  }

  // False: the app broke the protocol, or its connection failed; drop it.
  bool handle(App& app, const std::uint8_t* p, std::size_t n) {
    Reader r{p, n};
    std::uint32_t frame, type;
    if (!r.u32(frame) || frame != kFrame || !r.u32(type))
      return false;
    if (app.uid == 0) {
      std::uint32_t version;
      std::string package, process;
      Launch launch;
      // The version first: an a4l of another version is told apart from one
      // that breaks the protocol.
      if ((type != Register && type != Open) || !r.u32(version))
        return false;
      if (version != kVersion) {
        log::w(kTag, "pid {}: refused (version {}, not {})", app.pid, version,
               kVersion);
        return false;
      }
      if (type == Open) {
        std::vector<std::string> session;
        std::string link;
        if (r.str(package, kMaxName) && r.str(link, kMaxLink) &&
            (link.empty() || valid_link(link)) &&
            r.strs(session, kMaxSessionEnv) && r.n == 0) {
          // What this broker has is kept: it is the session it was started in.
          std::string took;
          for (const std::string& e : session) {
            const auto eq = e.find('=');
            if (eq == std::string::npos || eq + 1 >= e.size() ||
                !session_env_name(std::string_view(e).substr(0, eq)))
              continue;
            const std::string name = e.substr(0, eq);
            if (std::getenv(name.c_str()) == nullptr &&
                ::setenv(name.c_str(), e.c_str() + eq + 1, 0) == 0)
              took += (took.empty() ? "" : ", ") + name;
          }
          if (!took.empty())
            log::i(kTag, "took {} from the session of pid {}", took, app.pid);
          send_to(app.fd, Writer().u32(Opened).u32(open(app, package, link)));
        }
        return false;  // answered: the connection has no other use
      }
      if (!r.str(package, kMaxName) || !r.str(process, kMaxName) ||
          !r.str(launch.apk, kMaxLaunchString) ||
          !r.strs(launch.args, kMaxLaunchArgs) ||
          !r.strs(launch.env, kMaxLaunchEnv) || r.n != 0)
        return false;
      if (!valid_package(package)) {
        log::w(kTag, "pid {}: refused (package '?')", app.pid);
        return false;
      }
      std::string_view of;
      if (process.empty()) {
        process = package;
      } else if (!valid_process(process, of) || of != package) {
        log::w(kTag, "pid {}: refused (process '?' of {})", app.pid, package);
        return false;
      }
      const std::uint32_t uid = uids_.uid_for(package);
      if (uid == 0) {
        log::w(kTag, "no uid left for {}", package);
        return false;
      }
      app.uid = uid;
      app.package = package;
      app.process = process;
      log::i(kTag, "app {}: {} pid {} uid {}", app.id, process, app.pid, uid);
      // A record that does not hold is not kept; the app is registered all
      // the same, and the last good record stays. A run with --process sends
      // none.
      if (!launch.apk.empty() && !records_.save(package, launch))
        log::w(kTag, "app {}: no launch record kept for {}", app.id, package);
      if (!send_to(app.fd, Writer().u32(Registered).u32(uid).u32(app.id)))
        return false;
      started(process, app);
      return true;
    }
    if (type == ListProcesses) {
      std::uint64_t request;
      if (!r.u64(request) || r.n != 0)
        return false;
      Writer w;
      w.u32(Processes).u64(request);
      // As many as one datagram holds (256 apps with the longest names do
      // not); they are listed oldest first.
      std::vector<const App*> mine;
      std::size_t size = 4 + 4 + 8 + 4;  // frame, type, request, count
      for (const auto& [id, a] : apps_) {
        if (a.uid == 0 || a.package != app.package)
          continue;
        size += 4 + a.process.size() + 4;
        if (size > kMaxDatagram)
          break;
        mine.push_back(&a);
      }
      w.u32(static_cast<std::uint32_t>(mine.size()));
      for (const App* a : mine)
        w.str(a->process).u32(a->pid);
      return send_to(app.fd, w);
    }
    if (type == Publish) {
      std::string name;
      if (!r.str(name, kMaxName) || r.n != 0 || name.empty())
        return false;
      if (name.rfind(kAppPrefix, 0) == 0) {
        log::w(kTag, "app {}: may not publish '{}'", app.id, name);
        return true;
      }
      if (app.names.size() >= kMaxNamesPerApp && app.names.count(name) == 0)
        return false;
      // As ServiceManager.addService: the last to add a name has it.
      if (auto it = names_.find(name);
          it != names_.end() && it->second != app.id) {
        App& holder = apps_.at(it->second);
        if (name.rfind(kProviderPrefix, 0) == 0 &&
            holder.package != app.package) {
          log::w(kTag, "app {}: may not publish '{}', which {} has", app.id,
                 name, holder.package);
          return true;
        }
        holder.names.erase(name);
      }
      names_[name] = app.id;
      app.names.insert(name);
      return true;
    }
    if (type == Lookup) {
      std::uint64_t request;
      std::string name;
      if (!r.u64(request) || !r.str(name, kMaxName) || r.n != 0)
        return false;
      return lookup(app, request, name);
    }
    if (type == FindPackage) {
      std::uint64_t request;
      std::string package;
      if (!r.u64(request) || !r.str(package, kMaxName) || r.n != 0)
        return false;
      return find_package(app, request, package);
    }
    if (type == OwnAccountType) {
      std::string account_type;
      if (!r.str(account_type, kMaxName) || r.n != 0)
        return false;
      own_account_type(app, account_type);
      return true;
    }
    if (type == ListAccountTypes) {
      std::uint64_t request;
      if (!r.u64(request) || r.n != 0)
        return false;
      return list_account_types(app, request);
    }
    if (type == ListPackages) {
      std::uint64_t request;
      if (!r.u64(request) || r.n != 0)
        return false;
      return list_packages(app, request);
    }
    if (type == Uninstall) {
      std::uint64_t request;
      std::string package;
      if (!r.u64(request) || !r.str(package, kMaxName) || r.n != 0)
        return false;
      return uninstall(app.id, request, package);
    }
    if (type == Installed) {
      std::string package;
      std::uint32_t replacing;
      if (!r.str(package, kMaxName) || !r.u32(replacing) || replacing > 1 ||
          r.n != 0)
        return false;
      installed(app.id, package, replacing == 1);
      // The asking app may be gone with the rest, and `app` with it.
      return true;
    }
    return false;
  }

  // ── Account types ────────────────────────────────────────────────────────

  // As on Android, where the authenticator installed first keeps the type. An
  // owner whose APK is gone, or is another package now, is not installed.
  void own_account_type(const App& app, const std::string& type) {
    const std::string owner = owners_.owner(type);
    if (owner == app.package)
      return;
    if (app.process != app.package || !valid_account_type(type)) {
      log::w(kTag, "app {}: may not own an account type", app.id);
      return;
    }
    if (!owner.empty()) {
      std::string apk;
      const PackageFacts* f = facts_for(owner, apk);
      if (f != nullptr && f->is_package) {
        log::w(kTag, "app {}: account type {} is {}'s, not {}'s", app.id, type,
               owner, app.package);
        return;
      }
    }
    if (owners_.set(type, app.package))
      log::i(kTag, "app {}: account type {} is {}'s", app.id, type,
             app.package);
  }

  bool list_account_types(const App& app, std::uint64_t request) {
    Writer w;
    w.u32(AccountTypes).u64(request);
    std::vector<std::pair<std::string_view, std::string_view>> list;
    std::size_t size = 4 + 4 + 8 + 4;  // frame, type, request, count
    for (const auto& [type, package] : owners_.all()) {
      size += 4 + type.size() + 4 + package.size();
      if (size > kMaxDatagram)
        break;
      list.emplace_back(type, package);
    }
    w.u32(static_cast<std::uint32_t>(list.size()));
    for (const auto& [type, package] : list)
      w.str(type).str(package);
    return send_to(app.fd, w);
  }

  // ── Packages ─────────────────────────────────────────────────────────────

  // Answers ListPackages: what is in the package directory, and the packages
  // that have a process registered.
  bool list_packages(const App& app, std::uint64_t request) {
    std::vector<std::string> names =
        installed_packages(packages_dir_, kMaxApps * 4);
    for (const auto& [id, a] : apps_) {
      if (a.uid != 0)
        names.push_back(a.package);
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    std::size_t size = 4 + 4 + 8 + 4;  // frame, type, request, count
    std::size_t count = 0;
    for (; count < names.size(); ++count) {
      size += 4 + names[count].size();
      if (size > kMaxDatagram)
        break;
    }
    Writer w;
    w.u32(Packages).u64(request).u32(static_cast<std::uint32_t>(count));
    for (std::size_t i = 0; i < count; ++i)
      w.str(names[i]);
    return send_to(app.fd, w);
  }

  // The directory an app's run took for `name`: the one in its launch record,
  // or, where that has none, this broker's own, which the app was started
  // with, or the usual one. Empty where there is no absolute one, and where
  // the package directory is not in this broker's data home: its apps' data
  // may be elsewhere, and what is in that home another package directory's.
  std::string home_of(const Launch& launch,
                      std::string_view name,
                      std::string_view usual) const {
    for (const std::string& e : launch.env) {
      if (e.size() > name.size() + 1 && e.compare(0, name.size(), name) == 0 &&
          e[name.size()] == '=' && e[name.size() + 1] == '/')
        return e.substr(name.size() + 1);
    }
    if (packages_dir_ !=
        own_home("XDG_DATA_HOME", kUsualData) + "/a4l/packages")
      return {};
    return own_home(name, usual);
  }

  static constexpr std::string_view kUsualData = "/.local/share";

  // This broker's own directory for `name`, as home_of says it.
  static std::string own_home(std::string_view name, std::string_view usual) {
    if (const char* own = std::getenv(std::string(name).c_str());
        own != nullptr && *own == '/')
      return own;
    if (const char* home = std::getenv("HOME"); home != nullptr && *home == '/')
      return std::string(home).append(usual);
    return {};
  }

  // Answers Uninstall. Only the app the package's description names as its
  // installer may remove it, and never itself. As Android does, the package's
  // processes are killed first, and what the package kept goes with it: its
  // data and cache (home_of), and its launch record.
  bool uninstall(std::uint32_t asker_id,
                 std::uint64_t request,
                 const std::string& package) {
    const App& asker = apps_.at(asker_id);
    const int fd = asker.fd;
    auto answer = [&](UninstallStatus status, std::uint32_t uid) {
      return send_to(
          fd, Writer().u32(Uninstalled).u64(request).u32(status).u32(uid));
    };
    if (asker.uid == 0)
      return false;
    if (installed_apk(packages_dir_, package).empty())
      return answer(kUninstallNotInstalled, 0);
    if (package == asker.package ||
        installed_installer(packages_dir_, package) != asker.package) {
      log::w(kTag, "{} may not uninstall {}: it did not install it",
             asker.package, package);
      return answer(kUninstallNotInstaller, 0);
    }
    const std::string asker_name = asker.package;
    const Stopped stopped = stop_package(package);
    // Out of the package directory and the data homes in a rename each, so
    // the package is gone when the answer is: deleting what it had, which
    // for a large app takes seconds, is left to a child and holds up no
    // other app's lookups.
    std::vector<std::string> gone;
    std::vector<std::string> homes;
    if (std::string aside = set_aside_installed(packages_dir_, package);
        !aside.empty()) {
      gone.push_back(std::move(aside));
    } else {
      log::w(kTag, "{} could not be removed from {}", package, packages_dir_);
      return answer(kUninstallFailed, 0);
    }
    Launch launch;
    const bool recorded = records_.load(package, launch);
    for (const auto& [name, usual] :
         {std::pair{std::string_view("XDG_DATA_HOME"), kUsualData},
          std::pair{std::string_view("XDG_CACHE_HOME"),
                    std::string_view("/.cache")}}) {
      const std::string home = home_of(launch, name, usual);
      if (home.empty())
        continue;
      const std::string in = home + "/a4l/";
      const std::string aside = in + ".gone." + package + "." +
                                std::to_string(::getpid()) + "." +
                                std::to_string(++removals_);
      homes.push_back(in);
      // remove_all does not follow a link.
      if (::rename((in + package).c_str(), aside.c_str()) == 0)
        gone.push_back(aside);
      else if (errno != ENOENT)
        log::w(kTag, "{}: its files under {} were not removed: {}", package, in,
               std::strerror(errno));
    }
    if (recorded)
      records_.remove(package);
    remove_later(gone, homes);
    facts_.erase(package);
    // With the uid it had: the registry keeps it for a package that returns.
    tell_package(kPackageRemoved, package, asker_name);
    log::i(kTag, "{} uninstalled {}: {} process(es) stopped", asker_name,
           package, stopped.count);
    return answer(kUninstalled, uids_.find(package));
  }

  struct Stopped {
    std::size_t count = 0;
    bool main = false;  // its main process ran, or was being started
  };

  // Stops every process of `package`, the ones still starting too (each a
  // session of its own), and waits for them to be gone: half a second at
  // most, as every app waits on this thread.
  Stopped stop_package(const std::string& package) {
    Stopped out;
    std::vector<std::uint32_t> ids;
    std::vector<pid_t> pids;
    for (const auto& [id, a] : apps_) {
      if (a.uid != 0 && a.package == package) {
        ids.push_back(id);
        pids.push_back(static_cast<pid_t>(a.pid));
        out.main = out.main || a.process == package;
        ::kill(static_cast<pid_t>(a.pid), SIGKILL);
      }
    }
    std::vector<std::string> starting;
    for (const auto& [process, start] : starting_) {
      std::string_view of;
      if (valid_process(process, of) && of == package) {
        starting.push_back(process);
        ::kill(-start.pid, SIGKILL);
      }
    }
    for (const std::string& process : starting) {
      out.main = out.main || process == package;
      fail(process, "was stopped while it started");
      ++out.count;
    }
    for (const std::uint32_t id : ids)
      drop(id);
    out.count += ids.size();
    // A run the broker started is its child, and is there for kill(2) until
    // it is collected: reap() does that, here too.
    for (int n = 0; n < 50 && !pids.empty(); ++n) {
      reap();
      std::erase_if(
          pids, [](pid_t p) { return ::kill(p, 0) != 0 && errno == ESRCH; });
      if (!pids.empty())
        ::usleep(10'000);
    }
    return out;
  }

  // Installed: a version of `package` was installed, maybe over the code its
  // processes run. They are stopped, as Android stops a package it updates,
  // and the main process is started again where one ran: what it published
  // is asked for by the apps that had links to it. No screen is opened for
  // it; `a4l open` does that.
  // Tells the apps that a package came, changed or went: every registered
  // process but the installer's, which the installer tells itself, and the
  // package's own. A message that cannot be sent is a connection the next
  // read drops.
  void tell_package(PackageChange change,
                    const std::string& package,
                    const std::string& installer) {
    Writer w;
    w.u32(PackageChanged).u32(change).str(package).u32(uids_.find(package));
    int told = 0;
    for (const auto& [id, a] : apps_) {
      if (a.uid == 0 || a.package == installer || a.package == package)
        continue;
      if (send_to(a.fd, w))
        ++told;
    }
    if (told > 0)
      log::i(kTag, "{} process(es) told that {} was {}", told, package,
             change == kPackageAdded      ? "installed"
             : change == kPackageReplaced ? "updated"
                                          : "removed");
  }

  void installed(std::uint32_t asker_id,
                 const std::string& package,
                 bool replacing) {
    const App& asker = apps_.at(asker_id);
    if (asker.uid == 0 || !valid_package(package) ||
        installed_apk(packages_dir_, package).empty())
      return;
    if (installed_installer(packages_dir_, package) != asker.package) {
      log::w(kTag, "{} is not heard on {}: it did not install it",
             asker.package, package);
      return;
    }
    const std::string asker_name = asker.package;  // `asker` may go below
    facts_.erase(package);
    tell_package(replacing ? kPackageReplaced : kPackageAdded, package,
                 asker_name);
    // Whatever the installer says of it, a process of the package that runs
    // is one of the code there was.
    const Stopped stopped = stop_package(package);
    if (stopped.count == 0)
      return;
    pid_t pid = -1;
    Launch launch;
    if (stopped.main && starting_.size() < kMaxApps &&
        launch_of(App{}, package, launch)) {
      launch.args.push_back("--process=" + package);
      pid = spawn(launch);
      if (pid >= 0) {
        Start s;
        s.pid = pid;
        s.deadline = Clock::now() + std::chrono::milliseconds(kStartTimeoutMs);
        starting_.emplace(package, std::move(s));
      }
    }
    log::i(kTag, "{} replaced {}: {} process(es) stopped{}", asker_name,
           package, stopped.count,
           pid >= 0 ? ", started again, pid " + std::to_string(pid)
                    : std::string());
  }

  // Answers FindPackage: the facts of a package that is in the package
  // directory, read from its newest version's base APK, or of one that has
  // registered, read from the APK its launch record names while that APK
  // still is it; and that APK. An installed package that has not run yet gets
  // its uid here: it is the one it will run with.
  bool find_package(const App& app,
                    std::uint64_t request,
                    const std::string& package) {
    Writer w;
    w.u32(Package).u64(request);
    std::uint32_t uid = valid_package(package) ? uids_.find(package) : 0;
    if (uid == 0 && !installed_apk(packages_dir_, package).empty())
      uid = uids_.uid_for(package);
    std::string apk;
    const PackageFacts* f = uid != 0 ? facts_for(package, apk) : nullptr;
    const int fd = f != nullptr && f->is_package
                       ? ::open(apk.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY)
                       : -1;
    struct stat st{};
    // The file the facts were read from, not one put in its place since.
    if (fd < 0 || ::fstat(fd, &st) != 0 || st.st_dev != f->dev ||
        st.st_ino != f->ino) {
      if (fd >= 0)
        ::close(fd);
      return send_to(app.fd, w.u32(kNotFound));
    }
    w.u32(kFound).u32(uid).u32(f->version_code).str(f->version_name);
    w.u32(f->min_sdk).u32(f->target_sdk);
    const bool ok = send_to(app.fd, w, fd);
    ::close(fd);
    return ok;
  }

  // The facts of `package`'s APK, the installed one or else the recorded
  // one, read once per version of the file; nullptr when it has neither or
  // the APK cannot be read. `apk` is set to its path.
  const PackageFacts* facts_for(const std::string& package, std::string& apk) {
    // What is installed is the package, whatever APK it was last run from.
    apk = installed_apk(packages_dir_, package);
    if (apk.empty()) {
      Launch launch;
      if (!records_.load(package, launch) || launch.apk.empty())
        return nullptr;
      apk = launch.apk;
    }
    struct stat st{};
    if (::stat(apk.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
      return nullptr;
    const std::int64_t mtime_ns =
        static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000 +
        st.st_mtim.tv_nsec;
    auto it = facts_.find(package);
    if (it != facts_.end() && it->second.dev == st.st_dev &&
        it->second.ino == st.st_ino && it->second.size == st.st_size &&
        it->second.mtime_ns == mtime_ns)
      return &it->second;
    if (it != facts_.end())
      facts_.erase(it);
    if (facts_.size() >= kMaxApps)
      facts_.erase(facts_.begin());
    PackageFacts f;
    f.dev = st.st_dev;
    f.ino = st.st_ino;
    f.size = st.st_size;
    f.mtime_ns = mtime_ns;
    pkg::ZipError zerr{};
    std::optional<pkg::Apk> zip = pkg::Apk::open(apk, zerr);
    if (!zip) {
      log::w(kTag, "{}: its recorded APK cannot be opened", package);
      return nullptr;
    }
    const auto bytes = zip->read("AndroidManifest.xml", zerr);
    pkg::Manifest m;
    if (!bytes || !pkg::parse_manifest(*bytes, m).is_ok()) {
      log::w(kTag, "{}: its recorded APK has no manifest that parses", package);
      return nullptr;
    }
    f.is_package = m.package == package;
    if (!f.is_package)
      log::w(kTag, "{}: its recorded APK is now another package", package);
    f.version_code = m.version_code.value_or(0);
    f.version_name = m.version_name;
    f.min_sdk = static_cast<std::uint32_t>(std::max(0, m.min_sdk.value_or(0)));
    f.target_sdk =
        static_cast<std::uint32_t>(std::max(0, m.target_sdk.value_or(0)));
    return &facts_.emplace(package, std::move(f)).first->second;
  }

  bool lookup(App& app, std::uint64_t request, const std::string& name) {
    Writer w;
    w.u32(LookedUp).u64(request);
    std::uint32_t owner_id = owner_of(name);
    // One that has ended, and whose end is read after this: an app that binds
    // again as soon as a process of its own dies was given the dead link.
    while (owner_id != 0 && owner_id != app.id &&
           hung_up(apps_.at(owner_id).fd)) {
      drop(owner_id);
      owner_id = owner_of(name);
    }
    if (owner_id == 0 && name.rfind(kAppPrefix, 0) == 0)
      return start(app, request, name.substr(kAppPrefix.size()));
    if (owner_id == 0)
      return send_to(app.fd, w.u32(kNotFound).u32(0).u32(0).u32(0));
    if (owner_id == app.id)
      return send_to(app.fd,
                     w.u32(kSelf).u32(app.id).u32(app.uid).u32(app.pid));
    App& owner = apps_.at(owner_id);
    const auto pair = std::minmax(app.id, owner.id);
    if (pairs_.count(pair) != 0) {
      return send_to(
          app.fd,
          w.u32(kLinkExisting).u32(owner.id).u32(owner.uid).u32(owner.pid));
    }
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0)
      return send_to(app.fd, w.u32(kNotFound).u32(0).u32(0).u32(0));
    // The owner hears first, so a link it is told of exists before it is
    // asked to use it.
    const bool told = send_to(
        owner.fd, Writer().u32(Connect).u32(app.id).u32(app.uid).u32(app.pid),
        sv[0]);
    ::close(sv[0]);
    if (!told) {
      ::close(sv[1]);
      const std::uint32_t gone = owner.id;
      drop(gone);
      return send_to(app.fd, w.u32(kNotFound).u32(0).u32(0).u32(0));
    }
    pairs_.insert(pair);
    const bool ok = send_to(
        app.fd, w.u32(kLinkNew).u32(owner.id).u32(owner.uid).u32(owner.pid),
        sv[1]);
    ::close(sv[1]);
    return ok;
  }

  // The app a name leads to, or 0: the app that published it, or for
  // kAppPrefix + process, the run of that process (the one registered last).
  std::uint32_t owner_of(const std::string& name) const {
    if (name.rfind(kAppPrefix, 0) == 0) {
      const std::string_view process =
          std::string_view(name).substr(kAppPrefix.size());
      std::uint32_t found = 0;
      for (const auto& [id, a] : apps_) {
        if (a.uid != 0 && a.process == process)
          found = id;  // ids grow, so the last is the newest
      }
      return found;
    }
    const auto it = names_.find(name);
    return it == names_.end() ? 0 : it->second;
  }

  // ── Starting an app ──────────────────────────────────────────────────────

  // A lookup of an app's process that is not running: start it, or wait on
  // the start under way, if its package has a launch record. Answered when it
  // registers. The process is named with --process, the main one too: without
  // it a run is the process of the app's first Activity.
  bool start(App& asker, std::uint64_t request, const std::string& process) {
    auto answer = [&](LookupStatus status) {
      return send_to(
          asker.fd,
          Writer().u32(LookedUp).u64(request).u32(status).u32(0).u32(0).u32(0));
    };
    auto not_found = [&] { return answer(kNotFound); };
    // The asker hears at once that the app starts, so it need not wait.
    std::string_view package;
    if (!valid_process(process, package))
      return not_found();
    if (auto it = starting_.find(process); it != starting_.end()) {
      if (it->second.waiters.size() >= kMaxWaiters)
        return not_found();
      it->second.waiters.emplace_back(asker.id, request);
      return answer(kStarting);
    }
    Launch launch;
    if (starting_.size() >= kMaxApps ||
        !launch_of(asker, std::string(package), launch))
      return not_found();
    launch.args.push_back("--process=" + (process.size() > package.size()
                                              ? process.substr(package.size())
                                              : process));
    const pid_t pid = spawn(launch);
    if (pid < 0)
      return not_found();
    log::i(kTag, "app {} asked for {}: started it, pid {}", asker.id, process,
           pid);
    Start s;
    s.pid = pid;
    s.deadline = Clock::now() + std::chrono::milliseconds(kStartTimeoutMs);
    s.waiters.emplace_back(asker.id, request);
    starting_.emplace(process, std::move(s));
    return answer(kStarting);
  }

  // Open: the package's app is shown, or opens `link` where there is one.
  // `asker` is a connection that has not registered, and is none of the
  // apps. The link is not logged: it can carry an id or a key.
  OpenStatus open(const App& asker,
                  const std::string& package,
                  const std::string& link) {
    if (!valid_package(package))
      return kOpenUnknown;
    if (const std::uint32_t id = owner_of(std::string(kAppPrefix) + package);
        id != 0) {
      log::i(kTag, "pid {} asked for {}: it runs, and is asked to {}",
             asker.pid, package, link.empty() ? "show" : "open a link");
      if (!send_to(apps_.at(id).fd, Writer().u32(Show).str(link))) {
        drop(id);
        return kOpenFailed;
      }
      return kOpenShown;
    }
    if (auto it = starting_.find(package); it != starting_.end()) {
      it->second.show = true;
      it->second.link = link;
      return kOpenStarting;
    }
    Launch launch;
    if (starting_.size() >= kMaxApps || !launch_of(asker, package, launch))
      return kOpenUnknown;
    launch.args.push_back("--process=" + package);
    const pid_t pid = spawn(launch);
    if (pid < 0)
      return kOpenFailed;
    log::i(kTag, "pid {} asked for {}: started it, pid {}", asker.pid, package,
           pid);
    Start s;
    s.pid = pid;
    s.deadline = Clock::now() + std::chrono::milliseconds(kStartTimeoutMs);
    s.show = true;
    s.link = link;
    starting_.emplace(package, std::move(s));
    return kOpenStarting;
  }

  // How `package` is started: by its launch record, and where it is in the
  // package directory, from the APK installed there with the splits beside
  // it, whatever APK the record was made with. A package installed and never
  // run has no record: it is run as the app that asks is, by that app's
  // record without what was that app's own. For an asker that is no app
  // (Open), as the app that installed it is.
  bool launch_of(const App& asker, const std::string& package, Launch& out) {
    Launch l;
    const bool recorded = records_.load(package, l);
    std::vector<std::string> session;
    for (char** e = environ; *e != nullptr; ++e)
      session.emplace_back(*e);
    if (recorded)
      recorded_sound(session, &l);
    const std::string apk = installed_apk(packages_dir_, package);
    if (apk.empty()) {
      if (!recorded)
        return false;
      // A record outlives its APK when the file is removed by hand. Such a
      // package is not installed: starting it would only fail, after the
      // asking app was told it is on its way.
      if (::access(l.apk.c_str(), R_OK) != 0) {
        log::i(kTag, "{} was run from {}, which is gone: not started", package,
               l.apk);
        return false;
      }
      out = std::move(l);
      return true;
    }
    if (!recorded) {
      const std::string as = asker.uid != 0
                                 ? asker.package
                                 : installed_installer(packages_dir_, package);
      if (as.empty() || !records_.load(as, l))
        return false;
      log::i(kTag, "{} is installed and has not run: started as {} was",
             package, as);
      // Without what was that app's own: its signer pin would refuse this
      // one, and its surface id is taken.
      inherit_launch(&l);
      session_sound(session, &l);
    } else {
      // This package's own, from the version the record was made with.
      without_own_env(&l);
    }
    l.apk = apk;
    if (const std::string splits = installed_splits(apk);
        !splits.empty() && splits.size() <= kMaxLaunchString)
      l.env.push_back("ACL_SPLIT_APKS=" + splits);
    out = std::move(l);
    return true;
  }

  // `a4l run <apk> <args> --background`, by this broker's own a4l, in its
  // environment with the record's variables over it and ACL_BROKER naming
  // this broker. In a session of its own, so the broker's terminal does not
  // reach it.
  pid_t spawn(const Launch& l) {
    std::error_code ec;
    const std::string self =
        std::filesystem::read_symlink("/proc/self/exe", ec).string();
    if (ec || self.empty())
      return -1;
    std::vector<std::string> argv_s = {self, "run", l.apk};
    argv_s.insert(argv_s.end(), l.args.begin(), l.args.end());
    argv_s.emplace_back("--background");
    std::vector<std::string> env_s;
    for (char** e = environ; *e != nullptr; ++e) {
      const std::string_view kv(*e);
      const std::string_view name = kv.substr(0, kv.find('='));
      if (launch_env_of_session(name) ||
          (!launch_env_kept(name) && name.rfind("ACL_", 0) != 0))
        env_s.emplace_back(kv);
    }
    env_s.insert(env_s.end(), l.env.begin(), l.env.end());
    env_s.push_back("ACL_BROKER=" + socket_path_);
    without_rseq(&env_s);
    std::vector<char*> argv, envp;
    for (std::string& a : argv_s)
      argv.push_back(a.data());
    argv.push_back(nullptr);
    for (std::string& e : env_s)
      envp.push_back(e.data());
    envp.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawnattr_init(&attr);
    sigset_t none, defaults;
    sigemptyset(&none);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGCHLD);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID |
                                        POSIX_SPAWN_SETSIGMASK |
                                        POSIX_SPAWN_SETSIGDEF);
    pid_t pid = -1;
    const int err =
        ::posix_spawn(&pid, self.c_str(), &fa, &attr, argv.data(), envp.data());
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (err != 0) {
      log::w(kTag, "cannot start {}: {}", l.apk, std::strerror(err));
      return -1;
    }
    return pid;
  }

  // `process` registered, as `app`: the lookups waiting on it are answered
  // as any lookup of it is, and it is sent Show where Open asked for it. A
  // Show that cannot be sent is a connection the next read drops. `app` may
  // be gone when this returns: a lookup drops an app it cannot reach.
  void started(const std::string& process, const App& app) {
    auto it = starting_.find(process);
    if (it == starting_.end())
      return;
    const auto waiters = std::move(it->second.waiters);
    const bool show = it->second.show;
    const std::string link = std::move(it->second.link);
    starting_.erase(it);
    if (show)
      send_to(app.fd, Writer().u32(Show).str(link));
    const std::string name = std::string(kAppPrefix) + process;
    for (const auto& [id, request] : waiters) {
      auto a = apps_.find(id);
      if (a != apps_.end() && !lookup(a->second, request, name))
        drop(id);
    }
  }

  // An app that did not register: its waiters are told it was not found.
  void fail(const std::string& package, std::string_view why) {
    auto it = starting_.find(package);
    if (it == starting_.end())
      return;
    log::w(kTag, "{} {}", package, why);
    const auto waiters = std::move(it->second.waiters);
    starting_.erase(it);
    for (const auto& [id, request] : waiters) {
      auto a = apps_.find(id);
      if (a != apps_.end() && !send_to(a->second.fd, Writer()
                                                         .u32(LookedUp)
                                                         .u64(request)
                                                         .u32(kNotFound)
                                                         .u32(0)
                                                         .u32(0)
                                                         .u32(0)))
        drop(id);
    }
  }

  // Deletes the directories in a child, which the broker collects as it does
  // a run that ended. The child has none of the apps' connections: one the
  // broker closes meanwhile must read as closed to its app. Where no child
  // can be made they are deleted here.
  void remove_later(const std::vector<std::string>& dirs,
                    const std::vector<std::string>& homes) {
    if (dirs.empty())
      return;
    const pid_t pid = ::fork();
    if (pid > 0) {
      removers_.insert(pid);
      return;
    }
    if (pid == 0) {
      ::close(listen_);
      for (const auto& [id, a] : apps_)
        ::close(a.fd);
      ::setpriority(PRIO_PROCESS, 0, 10);
    }
    for (const std::string& d : dirs) {
      std::error_code ec;
      std::filesystem::remove_all(d, ec);
    }
    // And what a delete that was cut short left set aside in the same homes:
    // nothing else sweeps those. (The package directory's is AppInstaller's.)
    for (const std::string& home : homes) {
      std::error_code ec;
      std::vector<std::filesystem::path> left;
      for (const auto& e : std::filesystem::directory_iterator(home, ec)) {
        if (e.path().filename().string().rfind(".gone.", 0) == 0)
          left.push_back(e.path());
      }
      for (const auto& l : left)
        std::filesystem::remove_all(l, ec);
    }
    if (pid == 0)
      ::_exit(0);
  }

  // Every child that ended is collected, so none is left a zombie; one being
  // started fails its waiters.
  void reap() {
    int status;
    pid_t pid;
    while ((pid = ::waitpid(-1, &status, WNOHANG)) > 0) {
      if (removers_.erase(pid) != 0)
        continue;
      // Every child is a run the broker started; how it ended is the one
      // record of an app that left without a word.
      if (WIFSIGNALED(status))
        log::i(kTag, "run pid {} ended by signal {}", pid, WTERMSIG(status));
      else if (WIFEXITED(status))
        log::i(kTag, "run pid {} exited with {}", pid, WEXITSTATUS(status));
      for (const auto& [package, s] : starting_) {
        if (s.pid == pid) {
          fail(std::string(package), "ended before it registered");
          break;
        }
      }
    }
  }

  void expire() {
    const auto now = Clock::now();
    std::vector<std::string> late;
    for (const auto& [package, s] : starting_) {
      if (now >= s.deadline)
        late.push_back(package);
    }
    for (const std::string& package : late)
      fail(package, "did not register in time");
  }

  void drop(std::uint32_t id) {
    auto it = apps_.find(id);
    if (it == apps_.end())
      return;
    for (const std::string& name : it->second.names) {
      if (auto n = names_.find(name); n != names_.end() && n->second == id)
        names_.erase(n);
    }
    for (auto p = pairs_.begin(); p != pairs_.end();) {
      p = (p->first == id || p->second == id) ? pairs_.erase(p) : std::next(p);
    }
    if (it->second.uid != 0)
      log::i(kTag, "app {}: {} gone", id, it->second.process);
    ::close(it->second.fd);
    apps_.erase(it);
  }

  int listen_;
  std::set<pid_t> removers_;  // children deleting what an uninstall set aside
  unsigned removals_ = 0;
  UidRegistry& uids_;
  AccountOwners& owners_;
  const LaunchRecords& records_;
  std::string socket_path_;
  std::string packages_dir_;  // empty: none
  long idle_exit_ms_;         // 0: never
  std::function<bool()> stay_;
  std::unique_ptr<BusName> bus_;
  std::vector<std::uint8_t> buf_;
  std::map<std::string, Start> starting_;
  std::map<std::string, PackageFacts> facts_;
  std::uint32_t next_id_ = 1;
  std::map<std::uint32_t, App> apps_;
  std::map<std::string, std::uint32_t> names_;
  std::set<std::pair<std::uint32_t, std::uint32_t>> pairs_;
};

bool match(std::string_view arg, std::string_view key, std::string& value) {
  if (arg.substr(0, key.size()) != key)
    return false;
  value = std::string(arg.substr(key.size()));
  return true;
}

// The socket's directory: made 0700 if missing, else it must be a directory
// of this user's that no one else can enter.
bool own_directory(const std::string& dir) {
  if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
    log::e(kTag, "{}: {}", dir, std::strerror(errno));
    return false;
  }
  struct stat st{};
  if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      st.st_uid != ::getuid() || (st.st_mode & 077) != 0) {
    log::e(kTag, "{}: not a private directory of this user's", dir);
    return false;
  }
  return true;
}

int connect_to(const std::string& path) {
  sockaddr_un addr{};
  if (path.size() >= sizeof addr.sun_path)
    return -1;
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return -1;
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) !=
      0) {
    const int err = errno;
    ::close(fd);
    errno = err;
    return -1;
  }
  return fd;
}

}  // namespace

bool valid_package(std::string_view name) {
  if (name.empty() || name.size() > kMaxName)
    return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_';
  });
}

bool valid_link(std::string_view link) {
  const std::size_t colon = link.find(':');
  if (link.size() > kMaxLink || colon == std::string_view::npos || colon == 0 ||
      colon + 1 == link.size())
    return false;
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  };
  if (!letter(link[0]))
    return false;
  for (std::size_t i = 1; i < colon; ++i) {
    const char c = link[i];
    if (!letter(c) && !(c >= '0' && c <= '9') && c != '+' && c != '-' &&
        c != '.')
      return false;
  }
  return std::all_of(link.begin(), link.end(), [](char c) {
    return static_cast<unsigned char>(c) > 0x20 && c != 0x7f;
  });
}

bool valid_process(std::string_view name, std::string_view& package) {
  if (name.size() > kMaxName)
    return false;
  const std::size_t colon = name.find(':');
  package = name.substr(0, colon);
  if (!valid_package(package))
    return false;
  if (colon == std::string_view::npos)
    return true;
  // valid_package's characters after the ':', at least one, and no second ':'.
  return valid_package(name.substr(colon + 1));
}

namespace {

// The listening socket systemd passed (sd_listen_fds(3): LISTEN_PID names
// this process, LISTEN_FDS is 1, the descriptor is 3), or -1. It must be
// what the broker would have made: a listening SOCK_SEQPACKET unix socket.
int passed_socket() {
  const char* pid = std::getenv("LISTEN_PID");
  const char* fds = std::getenv("LISTEN_FDS");
  const bool ours = pid != nullptr && fds != nullptr &&
                    std::string_view(pid) == std::to_string(::getpid()) &&
                    std::string_view(fds) == "1";
  ::unsetenv("LISTEN_PID");
  ::unsetenv("LISTEN_FDS");
  ::unsetenv("LISTEN_FDNAMES");
  if (!ours)
    return -1;
  const int fd = 3;
  int type = 0, listening = 0;
  socklen_t len = sizeof type;
  socklen_t len2 = sizeof listening;
  if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0 ||
      type != SOCK_SEQPACKET ||
      ::getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &len2) != 0 ||
      listening == 0) {
    log::e(kTag,
           "the descriptor passed in is not a listening SOCK_SEQPACKET "
           "socket");
    return -1;
  }
  ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
  return fd;
}

}  // namespace

bool session_env_name(std::string_view name) {
  static constexpr std::array<std::string_view, 7> kNames = {
      "WAYLAND_DISPLAY",         "DISPLAY", "XDG_CURRENT_DESKTOP",
      "XDG_SESSION_TYPE",        "LANG",    "XDG_SESSION_DESKTOP",
      "DBUS_SESSION_BUS_ADDRESS"};
  return std::find(kNames.begin(), kNames.end(), name) != kNames.end();
}

bool start_broker(const std::string& path) {
  if (path.empty() || path != default_socket_path())
    return false;
  if (const char* no = std::getenv("ACL_BROKER_START");
      no != nullptr && std::string_view(no) == "0")
    return false;
  std::error_code ec;
  const std::string self =
      std::filesystem::read_symlink("/proc/self/exe", ec).string();
  if (ec || self.empty())
    return false;
  const auto up = [&path](int tries) {
    for (int n = 0; n < tries; ++n) {
      if (const int fd = connect_to(path); fd >= 0) {
        ::close(fd);
        return true;
      }
      ::usleep(50'000);
    }
    return false;
  };
  // By the session bus first, where a service file names the broker: it is
  // then the session's to keep, not this process's.
  if (start_by_bus_name() && up(60))
    return true;
  const std::string socket = "--socket=" + path;
  // Twice forked and in a session of its own: it is no child of this
  // process, which may be a launcher's and gone in a moment.
  const pid_t pid = ::fork();
  if (pid < 0)
    return false;
  if (pid == 0) {
    if (::setsid() < 0 || ::fork() != 0)
      ::_exit(0);
    // Nothing of the caller's is kept open: a launcher that reads this
    // process's output must not wait on the broker and the apps it starts.
    // Their log goes to the file ACL_BROKER_LOG names, else nowhere: the
    // apps write a great deal, and the runtime directory is memory.
    const int null = ::open("/dev/null", O_RDWR);
    const char* log_path = std::getenv("ACL_BROKER_LOG");
    const int out =
        log_path != nullptr && *log_path == '/'
            ? ::open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600)
            : -1;
    if (null >= 0) {
      ::dup2(null, 0);
      ::dup2(null, 1);
      ::dup2(out >= 0 ? out : null, 2);
    }
    ::execl(self.c_str(), self.c_str(), "broker", socket.c_str(),
            "--idle-exit=30", static_cast<char*>(nullptr));
    ::_exit(127);
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return up(60);
}

std::string default_socket_path() {
  const char* run = std::getenv("XDG_RUNTIME_DIR");
  if (run == nullptr || *run == '\0')
    return {};
  return std::string(run) + "/a4l/broker.sock";
}

std::string default_uids_path() {
  if (const char* data = std::getenv("XDG_DATA_HOME");
      data != nullptr && *data == '/')
    return std::string(data) + "/a4l/uids";
  if (const char* home = std::getenv("HOME"); home != nullptr && *home == '/')
    return std::string(home) + "/.local/share/a4l/uids";
  return {};
}

int run(int argc, const char* const* argv) {
  std::string socket_path = default_socket_path();
  std::string uids_path = default_uids_path();
  std::string launch_dir;
  std::string packages_dir = default_packages_dir();
  long idle_exit_ms = 0;
  for (int i = 0; i < argc; ++i) {
    std::string v;
    if (match(argv[i], "--socket=", v)) {
      socket_path = v;
    } else if (match(argv[i], "--uids=", v)) {
      uids_path = v;
    } else if (match(argv[i], "--launch=", v)) {
      launch_dir = v;
    } else if (match(argv[i], "--packages=", v)) {
      packages_dir = v;
    } else if (match(argv[i], "--idle-exit=", v) && !v.empty() &&
               v.size() <= 6 &&
               v.find_first_not_of("0123456789") == std::string::npos) {
      idle_exit_ms = std::stol(v) * 1000;
    } else {
      log::e(kTag,
             "usage: a4l broker [--socket=PATH] [--uids=PATH] [--launch=DIR]"
             " [--packages=DIR] [--idle-exit=SECONDS]");
      return 2;
    }
  }
  // A socket systemd listens on for this broker names itself.
  int listen_fd = passed_socket();
  const bool passed = listen_fd >= 0;
  if (passed) {
    sockaddr_un name{};
    socklen_t len = sizeof name;
    if (::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&name), &len) !=
            0 ||
        name.sun_family != AF_UNIX || name.sun_path[0] != '/') {
      log::e(kTag, "the socket passed in has no path");
      return 1;
    }
    socket_path = name.sun_path;
  }
  if (socket_path.empty() || uids_path.empty()) {
    log::e(kTag, "no socket or uid file path (XDG_RUNTIME_DIR, HOME)");
    return 2;
  }
  if (launch_dir.empty())
    launch_dir = std::filesystem::path(uids_path).parent_path() / "launch";
  const std::string dir = socket_path.substr(0, socket_path.rfind('/'));
  if (dir.empty() || !own_directory(dir))
    return 1;

  UidRegistry uids(uids_path);
  if (!uids.load())
    return 1;
  AccountOwners owners(std::filesystem::path(uids_path).parent_path() /
                       "accounts");
  if (!owners.load())
    return 1;

  // One broker to a socket, however each was started: the lock is held until
  // this process ends, and is the kernel's to release if it dies. Only under
  // it is a socket file left by a broker that ended taken away.
  const std::string lock_path = socket_path + ".lock";
  const int lock = ::open(lock_path.c_str(),
                          O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) {
    log::e(kTag, "a broker already runs on {}", socket_path);
    return 1;
  }
  if (!passed) {
    ::unlink(socket_path.c_str());
    sockaddr_un addr{};
    if (socket_path.size() >= sizeof addr.sun_path) {
      log::e(kTag, "{}: path too long", socket_path);
      return 1;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);
    // Non-blocking, so an app that goes between poll and accept costs nothing.
    listen_fd =
        ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listen_fd < 0 ||
        ::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr),
               sizeof addr) != 0 ||
        ::chmod(socket_path.c_str(), 0600) != 0 ||
        ::listen(listen_fd, 16) != 0) {
      log::e(kTag, "{}: {}", socket_path, std::strerror(errno));
      return 1;
    }
  }
  // The apps it starts end with a SIGCHLD that wakes poll, so they are
  // collected as they end.
  struct sigaction sa{};
  sa.sa_handler = [](int) {};
  sigemptyset(&sa.sa_mask);
  ::sigaction(SIGCHLD, &sa, nullptr);
  log::i(kTag,
         "listening on {}{} (uids in {}, launch records in {}, packages in "
         "{}){}",
         socket_path, passed ? ", a socket passed in" : "", uids_path,
         launch_dir, packages_dir,
         idle_exit_ms > 0
             ? ", until idle for " + std::to_string(idle_exit_ms / 1000) + " s"
             : std::string());
  const LaunchRecords records(launch_dir);
  Broker broker(listen_fd, uids, owners, records, socket_path, packages_dir,
                idle_exit_ms);
  // The session's broker, on the default socket, has the bus name: by it the
  // bus starts one and tells that one runs. A broker on a socket of its own
  // (a test's, a second profile's) is not the session's.
  if (socket_path == default_socket_path()) {
    broker.hold(BusName::take());
    // What an update left to do for the installed apps (refresh.h).
    start_refresh(packages_dir, "1");
  }
  // The SMS that come while the default SMS app does not run are kept for it.
  const SmsKeeper sms(default_sms_keep_dir(), socket_path);
  broker.stay_when([&sms] { return sms.watching(); });
  if (!broker.loop())
    return 1;
  // Idle. Its own socket goes first, still under the lock, so an app that
  // comes now finds no broker and starts one; a socket passed in stays with
  // whoever listens on it, and the app that connects to it waits there.
  if (!passed)
    ::unlink(socket_path.c_str());
  log::i(kTag, "no app for {} s: leaving", idle_exit_ms / 1000);
  return 0;
}

bool register_app(const std::string& package,
                  const std::string& process,
                  const std::string& apk,
                  const std::vector<std::string>& run_args,
                  bool record) {
  const char* want = std::getenv("ACL_BROKER");
  if (want == nullptr || *want == '\0')
    return false;
  const std::string path =
      std::string_view(want) == "1" ? default_socket_path() : want;
  std::string_view of;
  if (!valid_package(package) ||
      (!process.empty() && (!valid_process(process, of) || of != package))) {
    log::w(kTag, "package '{}' cannot register", package);
    return false;
  }
  int fd = connect_to(path);
  if (fd < 0 && start_broker(path)) {
    log::i(kTag, "no broker ran on {}: started one", path);
    fd = connect_to(path);
  }
  if (fd < 0) {
    log::w(kTag, "no broker on {}: {}", path, std::strerror(errno));
    return false;
  }
  // The broker answers at once; a broker that does not is not waited on.
  timeval tv{5, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  // How to start it again: what of a4l run's arguments and environment a
  // run in the background takes (launch.h). Without one it is not started.
  Launch launch;
  std::error_code ec;
  launch.apk = std::filesystem::absolute(apk, ec).lexically_normal().string();
  for (const std::string& a : run_args) {
    if (launch_arg_kept(a))
      launch.args.push_back(a);
  }
  for (char** e = environ; *e != nullptr; ++e) {
    const std::string_view kv(*e);
    const std::size_t eq = kv.find('=');
    // One that cannot be written on a line is left out, not the record.
    if (eq != std::string_view::npos && launch_env_kept(kv.substr(0, eq)) &&
        kv.size() <= kMaxLaunchString &&
        kv.find_first_of("\n\r") == std::string_view::npos)
      launch.env.emplace_back(kv);
  }
  keep_given_webview(std::getenv("ACL_WEBVIEW_GIVEN"), &launch);
  Writer w;
  w.u32(Register).u32(kVersion).str(package).str(process);
  if (!record)
    launch = Launch{};
  else if (ec || !valid_launch(launch)) {
    log::w(kTag,
           "{}: no launch record (an argument or variable it cannot "
           "keep); the broker will not start it",
           package);
    launch = Launch{};
  }
  w.str(launch.apk).u32(static_cast<std::uint32_t>(launch.args.size()));
  for (const std::string& a : launch.args)
    w.str(a);
  w.u32(static_cast<std::uint32_t>(launch.env.size()));
  for (const std::string& e : launch.env)
    w.str(e);
  if (w.b.size() > kMaxDatagram) {
    log::w(kTag, "{}: launch record too large; the broker will not start it",
           package);
    w = Writer();
    w.u32(Register).u32(kVersion).str(package).str(process).str("").u32(0).u32(
        0);
  }
  std::uint8_t buf[64];
  ssize_t got = -1;
  if (::send(fd, w.b.data(), w.b.size(), MSG_NOSIGNAL) ==
      static_cast<ssize_t>(w.b.size())) {
    do {
      got = ::recv(fd, buf, sizeof buf, 0);
    } while (got < 0 && errno == EINTR);
  }
  Reader r{buf, got > 0 ? static_cast<std::size_t>(got) : 0};
  std::uint32_t frame = 0, type = 0, uid = 0, id = 0;
  if (got <= 0 || !r.u32(frame) || !r.u32(type) || !r.u32(uid) || !r.u32(id) ||
      frame != kFrame || type != Registered || uid < kFirstUid ||
      uid > kLastUid) {
    log::w(kTag, "the broker on {} did not register {}", path, package);
    ::close(fd);
    return false;
  }
  timeval none{0, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);
  ::setenv("ACL_APP_UID", std::to_string(uid).c_str(), 1);
  ::setenv("ACL_BROKER_FD", std::to_string(fd).c_str(), 1);
  log::i(kTag, "registered {} with the broker: uid {}, app {}",
         process.empty() ? package : process, uid, id);
  return true;
}

namespace {

// Says why an app was not opened: on stderr, and with `tell` in a desktop
// notification too, for a launcher entry, whose stderr nobody reads and whose
// splash is all the user would see. Returns open_app's exit code for it.
int not_opened(bool tell, const std::string& package, const std::string& why) {
  std::fprintf(stderr, "open: %s\n", why.c_str());
  if (tell) {
    notify::NotifyContent c;
    c.app = "a4l";
    c.summary = package + " did not start";
    c.body = why;
    c.desktop_entry = package;
    notify::make_notify_backend()->notify(c);
  }
  return 1;
}

}  // namespace

int open_app(int argc, const char* const* argv) {
  static const char kUsage[] =
      "usage: a4l open <package> [--view=LINK] [--socket=PATH] "
      "[--notify]\n";
  std::string path, package, link;
  bool tell = false;
  for (int i = 0; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a.rfind("--socket=", 0) == 0) {
      path = a.substr(9);
    } else if (a.rfind("--view=", 0) == 0 && link.empty() &&
               valid_link(a.substr(7))) {
      link = a.substr(7);
    } else if (a == "--notify") {
      tell = true;
    } else if (a.rfind("--", 0) != 0 && package.empty() && valid_package(a)) {
      package = a;
    } else {
      std::fputs(kUsage, stderr);
      return 1;
    }
  }
  if (package.empty()) {
    std::fputs(kUsage, stderr);
    return 1;
  }
  // A link that must not be on a command line, which every user of the host
  // can read: the broker's own, for a notification, names a phone number.
  if (link.empty()) {
    if (const char* view = std::getenv("ACL_OPEN_VIEW");
        view != nullptr && valid_link(view))
      link = view;
  }
  if (path.empty()) {
    const char* want = std::getenv("ACL_BROKER");
    path = want != nullptr && *want != '\0' && std::string_view(want) != "1"
               ? want
               : default_socket_path();
  }
  // What of this session a broker started outside it lacks.
  std::vector<std::string> session;
  for (char** e = environ; *e != nullptr; ++e) {
    const std::string_view kv(*e);
    if (session_env_name(kv.substr(0, kv.find('='))) &&
        kv.size() <= kMaxLaunchString && session.size() < kMaxSessionEnv)
      session.emplace_back(kv);
  }
  Writer w;
  w.u32(Open).u32(kVersion).str(package).str(link).u32(
      static_cast<std::uint32_t>(session.size()));
  for (const std::string& e : session)
    w.str(e);
  std::uint8_t buf[32];
  ssize_t got = -1;
  // Twice at most: a broker that left as idle just as this connected takes
  // the connection with it, and the next is to the one started here.
  for (int attempt = 0; attempt < 2 && got <= 0; ++attempt) {
    int fd = path.empty() ? -1 : connect_to(path);
    if (fd < 0 && start_broker(path))
      fd = connect_to(path);
    if (fd < 0) {
      return not_opened(tell, package,
                        "no broker runs on " +
                            (path.empty() ? "the default socket" : path) +
                            "; start `a4l broker`");
    }
    // The broker answers at once; a broker that does not is not waited on.
    timeval tv{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (::send(fd, w.b.data(), w.b.size(), MSG_NOSIGNAL) ==
        static_cast<ssize_t>(w.b.size())) {
      do {
        got = ::recv(fd, buf, sizeof buf, 0);
      } while (got < 0 && errno == EINTR);
    }
    ::close(fd);
    if (got <= 0 && path != default_socket_path())
      break;
  }
  Reader r{buf, got > 0 ? static_cast<std::size_t>(got) : 0};
  std::uint32_t frame = 0, type = 0, status = 0;
  if (got <= 0 || !r.u32(frame) || !r.u32(type) || !r.u32(status) ||
      frame != kFrame || type != Opened) {
    return not_opened(
        tell, package,
        "the broker on " + path + " did not answer (another version of a4l?)");
  }
  switch (status) {
    case kOpenShown:
    case kOpenStarting:
      return 0;
    case kOpenUnknown:
      return not_opened(tell, package,
                        package +
                            " is not installed, and the broker has no record "
                            "of how it was run");
    default:
      return not_opened(tell, package, package + " could not be started");
  }
}

}  // namespace acl::broker
