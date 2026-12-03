// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.HostFiles to
// xdg-desktop-portal's org.freedesktop.portal.FileChooser (OpenFile, SaveFile)
// and the org.freedesktop.portal.Request Response signal (session bus).
// Freedesktop portal spec. No GPL-3.0 sources.
#include "svc/share/share_jni.h"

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
#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

#include "log/log.h"

namespace acl::share {
namespace {

constexpr std::string_view kTag = "svc.files";

struct Ask {
  bool save = false;
  bool multiple = false;
  std::string title;
  std::string current_name;
  std::vector<std::string> mime_types;
};

#if ACL_HAVE_SDBUS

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
        .withArguments(std::string{} /*parent_window*/, ask.title, options)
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

#endif  // ACL_HAVE_SDBUS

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
                              jstring current_name) {
  Ask ask;
  ask.save = save == JNI_TRUE;
  ask.multiple = multiple == JNI_TRUE;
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
                         "String;)[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_choose)},
  };
  if (env->RegisterNatives(cls, m, 1) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "RegisterNatives(HostFiles) failed");
  }
  env->DeleteLocalRef(cls);
}

}  // namespace acl::share
