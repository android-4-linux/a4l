// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test, against sdbus-c++ 2.x's public API (its
// headers, LGPL-2.1 with its header exception). No GPL-3.0 sources.
//
// What crosses between a4l and a shared libsdbus-c++ that may carry its own C++
// runtime (the arm64 board build links libc++ statically into each): strings,
// maps and variants; std::function callbacks; an sdbus::Error a4l throws in a
// handler and the library catches; a std::runtime_error a4l throws, which the
// library must catch as std::exception; and an sdbus::Error the library throws,
// which a4l catches both as itself and as std::exception. Over the session bus
// a private dbus-daemon gives (run_sdbus_boundary_test.py).

#include <sdbus-c++/sdbus-c++.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <future>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  } else {
    std::fprintf(stderr, "ok: %s\n", what);
  }
}

}  // namespace

int main() {
  const sdbus::ServiceName svc{"org.a4l.Boundary"};
  const sdbus::ObjectPath path{"/org/a4l/boundary"};
  const sdbus::InterfaceName ifc{"org.a4l.Boundary"};
  try {
    auto server = sdbus::createSessionBusConnection(svc);
    auto obj = sdbus::createObject(*server, path);
    obj->addVTable(
           sdbus::registerMethod("Echo").implementedAs(
               [](const std::string& s,
                  const std::map<std::string, sdbus::Variant>& m) {
                 std::string out = s;
                 for (const auto& [k, v] : m) {
                   out += "," + k + "=" + v.get<std::string>();
                 }
                 return out;
               }),
           sdbus::registerMethod("Fail").implementedAs([]() -> std::int32_t {
             throw sdbus::Error(sdbus::Error::Name{"org.a4l.Boundary.Failed"},
                                "on purpose");
           }),
           sdbus::registerMethod("Throw").implementedAs([]() -> std::int32_t {
             throw std::runtime_error("not an sdbus error");
           }))
        .forInterface(ifc);
    server->enterEventLoopAsync();

    auto client = sdbus::createSessionBusConnection();
    auto proxy = sdbus::createProxy(*client, svc, path);

    std::string echoed;
    proxy->callMethod("Echo")
        .onInterface(ifc)
        .withArguments(std::string("a4l"),
                       std::map<std::string, sdbus::Variant>{
                           {"k", sdbus::Variant(std::string("v"))}})
        .storeResultsTo(echoed);
    check(echoed == "a4l,k=v", "a string, a map and a variant, there and back");

    try {
      std::int32_t r = 0;
      proxy->callMethod("Fail").onInterface(ifc).storeResultsTo(r);
      check(false, "Fail returned");
    } catch (const sdbus::Error& e) {
      check(e.getName() == "org.a4l.Boundary.Failed" &&
                e.getMessage() == "on purpose",
            "an sdbus::Error thrown in a handler, back as the reply's error");
    }

    try {
      std::int32_t r = 0;
      proxy->callMethod("Throw").onInterface(ifc).storeResultsTo(r);
      check(false, "Throw returned");
    } catch (const sdbus::Error& e) {
      // "Unknown error occurred" here: the library did not see a4l's
      // std::runtime_error as a std::exception.
      check(e.getMessage() == "not an sdbus error",
            "a std::runtime_error thrown in a handler, caught by the library "
            "as std::exception");
    }

    auto absent =
        sdbus::createProxy(*client, sdbus::ServiceName{"org.a4l.Absent"}, path);
    try {
      std::int32_t r = 0;
      absent->callMethod("Nothing").onInterface(ifc).storeResultsTo(r);
      check(false, "a call to no service returned");
    } catch (const std::exception& e) {
      check(dynamic_cast<const sdbus::Error*>(&e) != nullptr,
            "an sdbus::Error the library threw, caught as std::exception");
    }

    std::promise<std::string> reply;
    auto got = reply.get_future();
    proxy->callMethodAsync("Echo")
        .onInterface(ifc)
        .withArguments(std::string("async"),
                       std::map<std::string, sdbus::Variant>{})
        .uponReplyInvoke([&reply](std::optional<sdbus::Error> err,
                                  std::string s) {
          reply.set_value(err ? std::string("error: ") + err->getMessage() : s);
        });
    client->enterEventLoopAsync();
    check(got.wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
              got.get() == "async",
          "an asynchronous call's reply through a callback");
    client->leaveEventLoop();
    server->leaveEventLoop();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: unexpected exception: %s\n", e.what());
    return 1;
  }
  if (failures != 0) {
    return 1;
  }
  std::printf(
      "OK: values, callbacks and exceptions cross a4l and libsdbus-c++\n");
  return 0;
}
