// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.HostFiles to
// xdg-desktop-portal's org.freedesktop.portal.FileChooser (OpenFile, SaveFile)
// and the org.freedesktop.portal.Request Response signal (session bus), or,
// built with -Dfile_chooser=zenity, to zenity(1)'s --file-selection dialog.
// Freedesktop portal spec; zenity's documented command line; the
// shared-mime-info globs2 format. No GPL-3.0 sources.
#include "svc/share/share_jni.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <unistd.h>

#include "acl_config.h"
#if ACL_FILE_CHOOSER_ZENITY
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#elif ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

#include "log/log.h"
#include "wm/shown_window.h"

namespace acl::share {
namespace {

constexpr std::string_view kTag = "svc.files";

struct Ask {
  bool save = false;
  bool multiple = false;
  bool directory = false;  // a folder, not a file
  std::string title;
  std::string current_name;
  std::vector<std::string> mime_types;
};

#if ACL_FILE_CHOOSER_ZENITY

// How long the user has to choose. A dialog left open longer is closed and
// taken as cancelled, so a chooser that hangs does not hold a thread for good.
constexpr std::chrono::minutes kChooseLimit{30};

// A zenity that could not be run is not tried again.
std::atomic<bool> g_no_zenity{false};

// The file name patterns for the MIME types asked for, from shared-mime-info's
// globs2 ("weight:type:pattern[:flags]"): "image/*" takes every image type's.
// None if a type has none, or the table is not there: then nothing is hidden.
std::vector<std::string> globs_for(const std::vector<std::string>& types) {
  std::vector<std::string> exact;
  std::vector<std::string> prefixes;
  for (const std::string& t : types) {
    if (t.empty() || t == "*/*")
      return {};  // anything goes
    if (t.size() > 2 && t.ends_with("/*"))
      prefixes.push_back(t.substr(0, t.size() - 1));
    else
      exact.push_back(t);
  }
  if (exact.empty() && prefixes.empty())
    return {};
  std::vector<std::string> dirs;
  const char* home = std::getenv("XDG_DATA_HOME");
  if (home != nullptr && *home != '\0')
    dirs.emplace_back(home);
  const char* sys = std::getenv("XDG_DATA_DIRS");
  std::string_view list = sys != nullptr && *sys != '\0'
                              ? std::string_view{sys}
                              : std::string_view{"/usr/local/share:/usr/share"};
  while (!list.empty()) {
    const std::size_t c = list.find(':');
    if (c != 0)
      dirs.emplace_back(list.substr(0, c));
    if (c == std::string_view::npos)
      break;
    list.remove_prefix(c + 1);
  }
  std::set<std::string> found;
  for (const std::string& d : dirs) {
    std::ifstream in(d + "/mime/globs2");
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line.front() == '#')
        continue;
      const std::size_t a = line.find(':');
      const std::size_t b = a == std::string::npos ? a : line.find(':', a + 1);
      if (b == std::string::npos)
        continue;
      const std::string type = line.substr(a + 1, b - a - 1);
      std::string glob = line.substr(b + 1);
      if (const std::size_t f = glob.find(':'); f != std::string::npos)
        glob.resize(f);
      bool wanted = false;
      for (const std::string& e : exact)
        wanted = wanted || type == e;
      for (const std::string& pre : prefixes)
        wanted = wanted || type.starts_with(pre);
      // A pattern with a separator or a quote would split zenity's filter.
      if (wanted && !glob.empty() &&
          glob.find_first_of(" |\"'") == std::string::npos)
        found.insert(glob);
    }
    if (!found.empty())
      break;  // the first table that knows the types, as the desktop reads it
  }
  return {found.begin(), found.end()};
}

// zenity's command line for the ask.
std::vector<std::string> zenity_args(const Ask& ask) {
  std::vector<std::string> a = {"zenity", "--file-selection",
                                "--title=" + ask.title};
  if (ask.directory) {
    a.emplace_back("--directory");
    return a;  // no file name filter for a folder
  }
  if (ask.save) {
    a.emplace_back("--save");
    a.emplace_back("--confirm-overwrite");
    if (!ask.current_name.empty() &&
        ask.current_name.find('/') == std::string::npos)
      a.emplace_back("--filename=" + ask.current_name);
  } else if (ask.multiple) {
    a.emplace_back("--multiple");
    a.emplace_back("--separator=\n");
  }
  if (const auto globs = globs_for(ask.mime_types); !globs.empty()) {
    std::string types;
    for (const std::string& m : ask.mime_types)
      types += types.empty() ? m : ", " + m;
    std::string filter = "--file-filter=" + types + " |";
    for (const std::string& g : globs)
      filter += " " + g;
    a.push_back(std::move(filter));
  }
  return a;
}

// Close every descriptor from `first` up in the child.
void close_from(posix_spawn_file_actions_t* fa, int first) {
#if ACL_HAVE_SPAWN_CLOSEFROM
  posix_spawn_file_actions_addclosefrom_np(fa, first);
#else
  std::error_code ec;
  for (const auto& e :
       std::filesystem::directory_iterator("/proc/self/fd", ec)) {
    const std::string name = e.path().filename().string();
    char* end = nullptr;
    const long fd = std::strtol(name.c_str(), &end, 10);
    if (end != name.c_str() && *end == '\0' && fd >= first)
      posix_spawn_file_actions_addclose(fa, static_cast<int>(fd));
  }
#endif
}

// Run zenity and wait for the user. The paths chosen; none if the user
// cancelled; nothing at all if zenity could not be run.
std::optional<std::vector<std::string>> choose(const Ask& ask) {
  if (g_no_zenity.load(std::memory_order_relaxed))
    return std::nullopt;
  int out[2] = {-1, -1};
  if (::pipe2(out, O_CLOEXEC) != 0)
    return std::nullopt;
  std::vector<std::string> args = zenity_args(ask);
  std::vector<char*> argv;
  for (std::string& s : args)
    argv.push_back(s.data());
  argv.push_back(nullptr);
  // The app's environment, less what points the loader at a4l's own
  // libraries: zenity's GTK must load the machine's.
  std::vector<char*> envp;
  for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
    if (std::strncmp(*e, "LD_LIBRARY_PATH=", 16) != 0 &&
        std::strncmp(*e, "LD_PRELOAD=", 11) != 0)
      envp.push_back(*e);
  }
  envp.push_back(nullptr);

  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&fa, out[1], 1);
  close_from(&fa, 3);
  // a4l blocks signals for its signal thread; zenity gets none blocked.
  posix_spawnattr_t sa;
  posix_spawnattr_init(&sa);
  sigset_t none;
  sigset_t dfl;
  sigemptyset(&none);
  sigfillset(&dfl);
  posix_spawnattr_setsigmask(&sa, &none);
  posix_spawnattr_setsigdefault(&sa, &dfl);
  posix_spawnattr_setflags(&sa, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  pid_t pid = 0;
  const int rc =
      ::posix_spawnp(&pid, "zenity", &fa, &sa, argv.data(), envp.data());
  posix_spawnattr_destroy(&sa);
  posix_spawn_file_actions_destroy(&fa);
  ::close(out[1]);
  if (rc != 0) {
    ::close(out[0]);
    if (!g_no_zenity.exchange(true, std::memory_order_relaxed))
      log::w(kTag, "zenity could not be run ({}); it is not tried again",
             std::strerror(rc));
    return std::nullopt;
  }
  log::i(kTag, "{} asked of zenity", ask.save ? "a place to save" : "a file");

  // Its output, until it ends or the user has had the time allowed.
  std::string text;
  const auto deadline = std::chrono::steady_clock::now() + kChooseLimit;
  bool timed_out = false;
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) {
      timed_out = true;
      break;
    }
    pollfd p{out[0], POLLIN, 0};
    const int n = ::poll(
        &p, 1, static_cast<int>(std::min<long long>(left.count(), 60'000)));
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      continue;
    char buf[4096];
    const ssize_t got = ::read(out[0], buf, sizeof(buf));
    if (got < 0 && errno == EINTR)
      continue;
    if (got <= 0)
      break;
    if (text.size() < (1u << 20))
      text.append(buf, static_cast<std::size_t>(got));
  }
  ::close(out[0]);
  if (timed_out)
    ::kill(pid, SIGTERM);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (timed_out) {
    log::w(kTag, "no answer from zenity in {} min; taken as cancelled",
           kChooseLimit.count());
    return std::vector<std::string>{};
  }
  const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  if (code == 127) {
    g_no_zenity.store(true, std::memory_order_relaxed);
    log::w(kTag, "zenity is not there; it is not tried again");
    return std::nullopt;
  }
  std::vector<std::string> paths;
  if (code == 0) {
    std::string_view rest{text};
    while (!rest.empty()) {
      const std::size_t nl = rest.find('\n');
      const std::string_view line = rest.substr(0, nl);
      if (!line.empty() && line.front() == '/')
        paths.emplace_back(line);
      if (nl == std::string_view::npos)
        break;
      rest.remove_prefix(nl + 1);
    }
  }
  log::i(kTag, "{}: {} file(s)", code == 0 ? "chosen" : "cancelled",
         paths.size());
  return paths;
}

#elif ACL_HAVE_SDBUS

// A file:// URI's path, its escapes undone. Anything else is not a file a4l
// can open, and gives nothing.
std::optional<std::string> file_path(std::string_view uri) {
  constexpr std::string_view kScheme = "file://";
  if (!uri.starts_with(kScheme))
    return std::nullopt;
  uri.remove_prefix(kScheme.size());
  if (uri.empty() || uri.front() != '/')
    return std::nullopt;  // file://host/... is not on this machine
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  std::string path;
  path.reserve(uri.size());
  for (std::size_t i = 0; i < uri.size(); ++i) {
    if (uri[i] == '%' && i + 2 < uri.size()) {
      const int hi = hex(uri[i + 1]);
      const int lo = hex(uri[i + 2]);
      if (hi >= 0 && lo >= 0) {
        const char c = static_cast<char>((hi << 4) | lo);
        if (c == '\0')
          return std::nullopt;
        path.push_back(c);
        i += 2;
        continue;
      }
    }
    path.push_back(uri[i]);
  }
  return path;
}

// The portal answers the call at once with a request handle; the answer itself
// comes later, as a Response signal, once the user has chosen. A portal that
// does not answer the call is not waited on for sd-bus's default 25 s.
constexpr std::chrono::seconds kCallTimeout{5};
// How long the user has to choose. A dialog left open longer is taken as
// cancelled, so a request the portal dropped does not hold a thread for good.
constexpr std::chrono::minutes kChooseLimit{30};

// A portal that gave no answer is not asked again (as svc/share's OpenURI).
std::atomic<bool> g_no_portal{false};
std::atomic<std::uint32_t> g_serial{0};

bool no_answer(const sdbus::Error& e) {
  const std::string_view name{e.getName()};
  return name.starts_with("org.freedesktop.DBus.Error.Spawn.") ||
         name == "org.freedesktop.DBus.Error.ServiceUnknown" ||
         name == "org.freedesktop.DBus.Error.NameHasNoOwner" ||
         name == "org.freedesktop.DBus.Error.NoReply" ||
         name == "org.freedesktop.DBus.Error.Timeout" ||
         name == "org.freedesktop.DBus.Error.TimedOut" ||
         name == "org.freedesktop.DBus.Error.UnknownInterface" ||
         name == "org.freedesktop.DBus.Error.UnknownMethod" ||
         name == "System.Error.ETIMEDOUT";
}

// What the Response signal brings, and whether it has come.
struct Answer {
  std::mutex mu;
  std::condition_variable cv;
  bool done = false;
  std::uint32_t response = 2;  // 0 chosen, 1 cancelled, 2 otherwise ended
  std::vector<std::string> uris;
};

// The path the portal gives the request: the caller's unique name without its
// colon and with its dots as underscores, and the token the caller chose.
std::string request_path(const std::string& unique_name,
                         const std::string& token) {
  std::string sender;
  for (const char c : unique_name) {
    if (c == ':')
      continue;
    sender.push_back(c == '.' ? '_' : c);
  }
  return "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
}

std::unique_ptr<sdbus::IProxy> watch_request(
    sdbus::IConnection& conn,
    const std::string& path,
    const std::shared_ptr<Answer>& answer) {
  auto proxy = sdbus::createProxy(
      conn, sdbus::ServiceName{"org.freedesktop.portal.Desktop"},
      sdbus::ObjectPath{path});
  proxy->uponSignal("Response")
      .onInterface(sdbus::InterfaceName{"org.freedesktop.portal.Request"})
      .call([answer](std::uint32_t response,
                     std::map<std::string, sdbus::Variant> results) {
        std::vector<std::string> uris;
        if (const auto it = results.find("uris"); it != results.end()) {
          try {
            uris = it->second.get<std::vector<std::string>>();
          } catch (const sdbus::Error&) {
            uris.clear();
          }
        }
        const std::lock_guard<std::mutex> lock(answer->mu);
        if (answer->done)
          return;
        answer->response = response;
        answer->uris = std::move(uris);
        answer->done = true;
        answer->cv.notify_all();
      });
  return proxy;
}

// Ask the portal for files and wait for the user. The paths chosen; none if
// the user cancelled; nothing at all if no portal answered.
std::optional<std::vector<std::string>> choose(const Ask& ask) {
  if (g_no_portal.load(std::memory_order_relaxed))
    return std::nullopt;
  try {
    auto conn = sdbus::createSessionBusConnection();
    const std::string token = "a4l" + std::to_string(::getpid()) + "_" +
                              std::to_string(g_serial.fetch_add(1));
    auto answer = std::make_shared<Answer>();
    // Watched before the call: a portal may answer before the call returns.
    const std::string expected =
        request_path(std::string{conn->getUniqueName()}, token);
    auto request = watch_request(*conn, expected, answer);
    std::unique_ptr<sdbus::IProxy> moved;  // an older portal's own path
    conn->enterEventLoopAsync();
    // The loop is left on every way out, a throw included, before the watches
    // above go: a Response then has no handler half taken down to reach.
    struct LeaveLoop {
      sdbus::IConnection& conn;
      ~LeaveLoop() { conn.leaveEventLoop(); }
    } leave{*conn};

    using Filter =
        sdbus::Struct<std::string,
                      std::vector<sdbus::Struct<std::uint32_t, std::string>>>;
    std::map<std::string, sdbus::Variant> options;
    options.emplace("handle_token", sdbus::Variant{token});
    options.emplace("modal", sdbus::Variant{true});
    if (ask.save) {
      if (!ask.current_name.empty())
        options.emplace("current_name", sdbus::Variant{ask.current_name});
    } else if (ask.directory) {
      options.emplace("directory", sdbus::Variant{true});
    } else if (ask.multiple) {
      options.emplace("multiple", sdbus::Variant{true});
    }
    std::vector<sdbus::Struct<std::uint32_t, std::string>> patterns;
    std::string names;
    for (const std::string& m : ask.mime_types) {
      if (m.empty() || m == "*/*")
        continue;
      patterns.emplace_back(1u, m);  // 1: a MIME type
      names += names.empty() ? m : ", " + m;
    }
    if (!patterns.empty()) {
      std::vector<Filter> filters{Filter{names, patterns}};
      options.emplace("filters", sdbus::Variant{filters});
      options.emplace("current_filter", sdbus::Variant{filters.front()});
    }

    auto desktop = sdbus::createProxy(
        *conn, sdbus::ServiceName{"org.freedesktop.portal.Desktop"},
        sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
    sdbus::ObjectPath handle;
    desktop->callMethod(ask.save ? "SaveFile" : "OpenFile")
        .withTimeout(kCallTimeout)
        .onInterface(sdbus::InterfaceName{"org.freedesktop.portal.FileChooser"})
        .withArguments(wm::shown_window().parent(), ask.title, options)
        .storeResultsTo(handle);
    if (std::string{handle} != expected)
      moved = watch_request(*conn, std::string{handle}, answer);
    log::i(kTag, "{} asked of the host portal",
           ask.save ? "SaveFile" : "OpenFile");

    std::unique_lock<std::mutex> lock(answer->mu);
    const bool answered =
        answer->cv.wait_for(lock, kChooseLimit, [&] { return answer->done; });
    const std::uint32_t response = answer->response;
    const std::vector<std::string> uris = answer->uris;
    lock.unlock();
    if (!answered) {
      log::w(kTag, "no answer from the portal in {} min; taken as cancelled",
             kChooseLimit.count());
      return std::vector<std::string>{};
    }
    std::vector<std::string> paths;
    if (response == 0) {
      for (const std::string& u : uris) {
        if (auto p = file_path(u))
          paths.push_back(std::move(*p));
        else
          log::w(kTag, "not a local file, left out: {}", u);
      }
    }
    log::i(kTag, "{}: {} file(s)", response == 0 ? "chosen" : "cancelled",
           paths.size());
    return paths;
  } catch (const sdbus::Error& e) {
    log::w(kTag, "file chooser failed ({}: {})", e.getName(), e.getMessage());
    if (no_answer(e) && !g_no_portal.exchange(true, std::memory_order_relaxed))
      log::w(kTag,
             "the host has no file chooser portal; it is not asked again");
    return std::nullopt;
  }
}

#else

std::optional<std::vector<std::string>> choose(const Ask&) {
  return std::nullopt;
}

#endif  // ACL_FILE_CHOOSER_ZENITY, ACL_HAVE_SDBUS

std::string utf(JNIEnv* env, jstring j) {
  if (j == nullptr)
    return {};
  const char* c = env->GetStringUTFChars(j, nullptr);
  std::string s(c != nullptr ? c : "");
  if (c != nullptr)
    env->ReleaseStringUTFChars(j, c);
  return s;
}

// HostFiles.nChoose: the chosen paths, an empty array if the user cancelled,
// null where there is no portal. Called off the app's main thread: it waits
// for the user.
jobjectArray JNICALL n_choose(JNIEnv* env,
                              jclass,
                              jboolean save,
                              jstring title,
                              jobjectArray mime_types,
                              jboolean multiple,
                              jstring current_name,
                              jboolean directory) {
  Ask ask;
  ask.save = save == JNI_TRUE;
  ask.multiple = multiple == JNI_TRUE;
  ask.directory = directory == JNI_TRUE;
  ask.title = utf(env, title);
  ask.current_name = utf(env, current_name);
  if (mime_types != nullptr) {
    const jsize n = env->GetArrayLength(mime_types);
    for (jsize i = 0; i < n; ++i) {
      auto* s = static_cast<jstring>(env->GetObjectArrayElement(mime_types, i));
      ask.mime_types.push_back(utf(env, s));
      env->DeleteLocalRef(s);
    }
  }
  const auto paths = choose(ask);
  if (!paths)
    return nullptr;
  jclass string_cls = env->FindClass("java/lang/String");
  if (string_cls == nullptr)
    return nullptr;
  jobjectArray out = env->NewObjectArray(static_cast<jsize>(paths->size()),
                                         string_cls, nullptr);
  env->DeleteLocalRef(string_cls);
  if (out == nullptr)
    return nullptr;
  for (std::size_t i = 0; i < paths->size(); ++i) {
    jstring s = env->NewStringUTF((*paths)[i].c_str());
    if (s == nullptr)
      return nullptr;
    env->SetObjectArrayElement(out, static_cast<jsize>(i), s);
    env->DeleteLocalRef(s);
  }
  return out;
}

}  // namespace

void register_file_chooser_natives(JNIEnv* env) {
  jclass cls = env->FindClass("org/acl/internal/HostFiles");
  if (cls == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "org.acl.internal.HostFiles not on the classpath");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nChoose"),
       const_cast<char*>("(ZLjava/lang/String;[Ljava/lang/String;ZLjava/lang/"
                         "String;Z)[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_choose)},
  };
  if (env->RegisterNatives(cls, m, 1) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "RegisterNatives(HostFiles) failed");
  }
  env->DeleteLocalRef(cls);
}

}  // namespace acl::share
