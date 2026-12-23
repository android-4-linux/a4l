// SPDX-License-Identifier: Apache-2.0
// Provenance: original test harness; libwayland-server and -client APIs
// (freedesktop, MIT); xdg-shell protocol (freedesktop, MIT). No GPL-3.0
// sources.
//
// wm::PingThread against a compositor in this process: a ping is answered while
// the client's own thread reads nothing, what else came is left for that thread
// and it is told, a thread that reads answers by itself, and a client that has
// not read for 5 s is not answered for.
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server-core.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "wm/ping_thread.h"
#include "xdg-shell-server-protocol.h"

namespace {
using Clock = std::chrono::steady_clock;

std::atomic<std::uint32_t> g_ponged{0};
std::atomic<std::uint32_t> g_ask{0};  // ping with this serial, once
std::atomic<bool> g_stop{false};
wl_resource* g_base = nullptr;

void pong(wl_client*, wl_resource*, std::uint32_t serial) {
  g_ponged = serial;
}
const struct xdg_wm_base_interface kBase = {nullptr, nullptr, nullptr, pong};

void bind(wl_client* c, void*, std::uint32_t version, std::uint32_t id) {
  g_base = wl_resource_create(c, &xdg_wm_base_interface,
                              static_cast<int>(version), id);
  wl_resource_set_implementation(g_base, &kBase, nullptr, nullptr);
}

void serve(wl_display* d) {
  while (!g_stop) {
    wl_event_loop_dispatch(wl_display_get_event_loop(d), 5);
    if (const std::uint32_t serial = g_ask.exchange(0); serial != 0)
      xdg_wm_base_send_ping(g_base, serial);
    wl_display_flush_clients(d);
  }
}

void on_global(void* data,
               wl_registry* r,
               std::uint32_t name,
               const char* interface,
               std::uint32_t) {
  if (std::strcmp(interface, "xdg_wm_base") == 0)
    *static_cast<void**>(data) =
        wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
}
void on_remove(void*, wl_registry*, std::uint32_t) {}

void on_ping(void*, wl_proxy* base, std::uint32_t serial) {
  constexpr std::uint32_t kPong = 3;  // xdg_wm_base's fourth request
  // wl_proxy_marshal: every libwayland has it (wl_proxy_marshal_flags came in
  // 1.20, which an older sysroot lacks).
  wl_proxy_marshal(base, kPong, serial);
}

bool answered(std::uint32_t serial, int ms) {
  const auto until = Clock::now() + std::chrono::milliseconds(ms);
  while (g_ponged != serial && Clock::now() < until)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return g_ponged == serial;
}

int run(wl_display* client) {
  void* base = nullptr;
  wl_registry* registry = wl_display_get_registry(client);
  const wl_registry_listener globals = {on_global, on_remove};
  wl_registry_add_listener(registry, &globals, &base);
  wl_display_roundtrip(client);
  if (base == nullptr)
    return std::puts("FAIL: no xdg_wm_base"), 1;
  auto* const proxy = static_cast<wl_proxy*>(base);
  void (*listener[])(void) = {reinterpret_cast<void (*)(void)>(on_ping)};
  wl_proxy_add_listener(proxy, listener, nullptr);

  std::atomic<int> woken{0};
  acl::wm::PingThread ping;
  if (!ping.start(client, proxy, [&] { ++woken; }))
    return std::puts("FAIL: not started"), 1;

  // This thread reads nothing, and what else came is still there for it.
  bool synced = false;
  wl_callback* sync = wl_display_sync(client);
  const wl_callback_listener done = {
      [](void* data, wl_callback*, std::uint32_t) {
        *static_cast<bool*>(data) = true;
      }};
  wl_callback_add_listener(sync, &done, &synced);
  wl_display_flush(client);
  g_ask = 1;
  if (!answered(1, 1500))
    return std::puts("FAIL: a ping waited for the busy thread"), 1;
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  if (woken == 0 || !ping.took_read() || ping.took_read())
    return std::puts("FAIL: the busy thread was not told of the read"), 1;
  wl_display_dispatch_pending(client);
  ping.read();
  if (!synced)
    return std::puts("FAIL: another event was lost"), 1;
  wl_callback_destroy(sync);

  // A thread that reads answers by itself, at once and with nobody else's help.
  const int before = woken;
  g_ask = 2;
  pollfd p{wl_display_get_fd(client), POLLIN, 0};
  if (::poll(&p, 1, 1000) != 1 || wl_display_prepare_read(client) != 0 ||
      wl_display_read_events(client) < 0)
    return std::puts("FAIL: the ping was not there to read"), 1;
  ping.read();
  wl_display_flush(client);
  if (!answered(2, 100))
    return std::puts("FAIL: a ping this thread read was not answered"), 1;
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  if (woken != before)
    return std::puts("FAIL: told of a read that was its own"), 1;

  // Nothing read for more than 5 s: the first ping is answered, later ones not.
  g_ask = 3;
  if (!answered(3, 1500))
    return std::puts("FAIL: the first ping of a hung client"), 1;
  std::this_thread::sleep_for(std::chrono::milliseconds(5300));
  g_ask = 4;
  if (answered(4, 800))
    return std::puts("FAIL: a hung client was answered for"), 1;
  ping.stop();
  wl_proxy_destroy(proxy);
  wl_registry_destroy(registry);
  return 0;
}
}  // namespace

int main() {
  int fds[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
    return 1;
  wl_display* server = wl_display_create();
  wl_global_create(server, &xdg_wm_base_interface, 1, nullptr, bind);
  wl_client_create(server, fds[0]);
  std::thread serving(serve, server);
  wl_display* client = wl_display_connect_to_fd(fds[1]);
  const int rc = client != nullptr ? run(client) : 1;
  if (client != nullptr)
    wl_display_disconnect(client);
  g_stop = true;
  serving.join();
  wl_display_destroy_clients(server);
  wl_display_destroy(server);
  if (rc == 0)
    std::puts("OK: pings answered for a busy thread, and not for a hung one");
  return rc;
}
