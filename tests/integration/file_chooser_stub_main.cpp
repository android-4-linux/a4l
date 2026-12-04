// SPDX-License-Identifier: Apache-2.0
// Provenance: original test helper; the XDG desktop portal FileChooser and
// Request D-Bus interfaces (org.freedesktop.portal.FileChooser,
// org.freedesktop.portal.Request, xdg-desktop-portal documentation).
// No GPL-3.0 sources.
//
// A stand-in file chooser portal for run_file_chooser_test.py. It owns
// org.freedesktop.portal.Desktop on the session bus it is started on and
// answers OpenFile and SaveFile as a user would, one call after another:
//   1. OpenFile: "hello world.txt" in the directory it is given
//   2. SaveFile: the name the app proposed, in that directory
//   3. OpenFile: "a.txt" and "b.txt"
//   4. OpenFile for a directory: "folder"
//   5. OpenFile: cancelled
//   6. OpenFile: "a.txt", to be added to the folder
//   7. and after: cancelled
// Each answer is the Response signal on the request's own path. It prints
// each call.
#include <sdbus-c++/sdbus-c++.h>

#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr const char* kService = "org.freedesktop.portal.Desktop";
constexpr const char* kPath = "/org/freedesktop/portal/desktop";

using Options = std::map<std::string, sdbus::Variant>;

std::string text(const Options& o, const std::string& key) {
  const auto it = o.find(key);
  if (it == o.end())
    return "-";
  try {
    return it->second.get<std::string>();
  } catch (const sdbus::Error&) {
    return "?";
  }
}

bool flag(const Options& o, const std::string& key) {
  const auto it = o.find(key);
  try {
    return it != o.end() && it->second.get<bool>();
  } catch (const sdbus::Error&) {
    return false;
  }
}

std::string filters(const Options& o) {
  using Filter =
      sdbus::Struct<std::string,
                    std::vector<sdbus::Struct<std::uint32_t, std::string>>>;
  const auto it = o.find("filters");
  if (it == o.end())
    return "-";
  std::string out;
  try {
    for (const Filter& f : it->second.get<std::vector<Filter>>()) {
      for (const auto& p : std::get<1>(f))
        out += (out.empty() ? "" : ",") + std::to_string(std::get<0>(p)) + ":" +
               std::get<1>(p);
    }
  } catch (const sdbus::Error&) {
    return "?";
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: acl-file-chooser-stub <directory>\n");
    return 2;
  }
  const std::string dir = argv[1];
  auto conn = sdbus::createSessionBusConnection(sdbus::ServiceName{kService});
  auto object = sdbus::createObject(*conn, sdbus::ObjectPath{kPath});
  std::vector<std::unique_ptr<sdbus::IObject>> requests;
  int calls = 0;

  auto answer = [&](const char* method, const std::string& title,
                    const Options& options) -> sdbus::ObjectPath {
    ++calls;
    std::string sender{object->getCurrentlyProcessedMessage().getSender()};
    std::string id;
    for (const char c : sender) {
      if (c != ':')
        id.push_back(c == '.' ? '_' : c);
    }
    const std::string path = "/org/freedesktop/portal/desktop/request/" + id +
                             "/" + text(options, "handle_token");
    std::printf(
        "STUB: %s %d title=%s multiple=%d directory=%d modal=%d filters=%s "
        "current_name=%s\n",
        method, calls, title.c_str(), flag(options, "multiple") ? 1 : 0,
        flag(options, "directory") ? 1 : 0, flag(options, "modal") ? 1 : 0,
        filters(options).c_str(), text(options, "current_name").c_str());
    std::fflush(stdout);

    std::uint32_t response = 0;
    std::vector<std::string> uris;
    if (calls == 1) {
      uris.push_back("file://" + dir + "/hello%20world.txt");
    } else if (calls == 2) {
      uris.push_back("file://" + dir + "/" + text(options, "current_name"));
    } else if (calls == 3) {
      uris.push_back("file://" + dir + "/a.txt");
      uris.push_back("file://" + dir + "/b.txt");
    } else if (calls == 4) {
      uris.push_back("file://" + dir + "/folder");
    } else if (calls == 6) {
      uris.push_back("file://" + dir + "/a.txt");
    } else {
      response = 1;
    }
    Options results;
    if (!uris.empty())
      results.emplace("uris", sdbus::Variant{uris});
    auto request = sdbus::createObject(*conn, sdbus::ObjectPath{path});
    request->emitSignal("Response")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.portal.Request"})
        .withArguments(response, results);
    requests.push_back(std::move(request));
    return sdbus::ObjectPath{path};
  };

  object
      ->addVTable(
          sdbus::registerMethod("OpenFile")
              .implementedAs([&](const std::string&, const std::string& title,
                                 const Options& options) {
                return answer("OpenFile", title, options);
              }),
          sdbus::registerMethod("SaveFile")
              .implementedAs([&](const std::string&, const std::string& title,
                                 const Options& options) {
                return answer("SaveFile", title, options);
              }))
      .forInterface(sdbus::InterfaceName{"org.freedesktop.portal.FileChooser"});

  std::printf("STUB: ready\n");
  std::fflush(stdout);
  conn->enterEventLoop();
  return 0;
}
