// SPDX-License-Identifier: Apache-2.0
// Provenance: original test harness; libwayland-server API, xdg-shell,
// linux-dmabuf and text-input protocols (freedesktop, MIT); KWin observed from
// outside, with WAYLAND_DEBUG on the client. No GPL-3.0 sources.
//
// A test compositor with an on-screen keyboard, of which there is only the
// room it takes. As KWin 5.27 does on a phone, it asks for a smaller window a
// moment after the text input is enabled, and for the full size when the text
// input is disabled, but only if the window is smaller by then. No headless
// compositor at hand does this. It takes dma-bufs and shows nothing.
//
// Usage: keyboard_compositor <socket>. The test ends it.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include <unistd.h>

#include <wayland-server.h>

#include "linux-dmabuf-unstable-v1-server-protocol.h"
#include "text-input-unstable-v3-server-protocol.h"
#include "xdg-shell-server-protocol.h"

namespace {

constexpr int kWidth = 800, kFull = 600, kSmall = 350;
constexpr std::uint32_t kArgb8888 = 0x34325241, kXrgb8888 = 0x34325258;

wl_display* g_display = nullptr;
std::uint32_t g_serial = 0;
wl_resource* g_window = nullptr;  // the surface with the toplevel
wl_resource* g_xdg_surface = nullptr;
wl_resource* g_toplevel = nullptr;
wl_resource* g_text_input = nullptr;
wl_event_source* g_shrink_timer = nullptr;
wl_event_source* g_frame_timer = nullptr;
wl_list g_frames;       // wl_callback resources of the window
bool g_mapped = false;  // a buffer was committed
bool g_entered = false;
int g_height = 0;  // of the window's last buffer
bool g_enable = false, g_disable = false;
#ifdef ZWP_TEXT_INPUT_V3_SHOW_INPUT_PANEL_SINCE_VERSION
bool g_panel = false;  // the on-screen keyboard was asked for
bool g_miss = false;  // does nothing about the next request for it, as KWin 6.8
                      // does with the first after it started
#endif
int g_times_up = 0;  // the third time, the window stays small after

void say(const char* what, int height) {
  std::printf("keyboard-compositor: %s %d\n", what, height);
  std::fflush(stdout);
}

void destroy(wl_client*, wl_resource* r) {
  wl_resource_destroy(r);
}

void configure(int height) {
  if (g_toplevel == nullptr || g_xdg_surface == nullptr)
    return;
  wl_array states;
  wl_array_init(&states);
  if (auto* s = static_cast<std::uint32_t*>(
          wl_array_add(&states, sizeof(std::uint32_t))))
    *s = XDG_TOPLEVEL_STATE_ACTIVATED;
  xdg_toplevel_send_configure(g_toplevel, kWidth, height, &states);
  wl_array_release(&states);
  xdg_surface_send_configure(g_xdg_surface, ++g_serial);
  say("configure", height);
}

int on_shrink(void*) {
  configure(kSmall);
  return 0;
}

int on_frame(void*) {
  wl_resource *cb, *next;
  wl_resource_for_each_safe(cb, next, &g_frames) {
    wl_callback_send_done(cb, 0);
    wl_resource_destroy(cb);
  }
  return 0;
}

// ── buffers: a height is all that is kept of one ──
const struct wl_buffer_interface buffer_impl = {destroy};

void params_add(wl_client*,
                wl_resource*,
                int32_t fd,
                uint32_t,
                uint32_t,
                uint32_t,
                uint32_t,
                uint32_t) {
  ::close(fd);
}
wl_resource* make_buffer(wl_client* c, uint32_t id, int32_t height) {
  wl_resource* b = wl_resource_create(c, &wl_buffer_interface, 1, id);
  wl_resource_set_implementation(
      b, &buffer_impl, reinterpret_cast<void*>(static_cast<intptr_t>(height)),
      nullptr);
  return b;
}
void params_create(wl_client* c,
                   wl_resource* r,
                   int32_t,
                   int32_t height,
                   uint32_t,
                   uint32_t) {
  zwp_linux_buffer_params_v1_send_created(r, make_buffer(c, 0, height));
}
void params_create_immed(wl_client* c,
                         wl_resource*,
                         uint32_t id,
                         int32_t,
                         int32_t height,
                         uint32_t,
                         uint32_t) {
  make_buffer(c, id, height);
}
const struct zwp_linux_buffer_params_v1_interface params_impl = {
    destroy, params_add, params_create, params_create_immed};

void dmabuf_create_params(wl_client* c, wl_resource* r, uint32_t id) {
  wl_resource* p = wl_resource_create(c, &zwp_linux_buffer_params_v1_interface,
                                      wl_resource_get_version(r), id);
  wl_resource_set_implementation(p, &params_impl, nullptr, nullptr);
}
const struct zwp_linux_dmabuf_v1_interface dmabuf_impl = {
    destroy, dmabuf_create_params, nullptr, nullptr};  // feedback: version 4

void bind_dmabuf(wl_client* c, void*, uint32_t version, uint32_t id) {
  wl_resource* r = wl_resource_create(c, &zwp_linux_dmabuf_v1_interface,
                                      static_cast<int>(version), id);
  wl_resource_set_implementation(r, &dmabuf_impl, nullptr, nullptr);
  for (const std::uint32_t format : {kArgb8888, kXrgb8888}) {
    zwp_linux_dmabuf_v1_send_format(r, format);
    if (version >= 3)
      zwp_linux_dmabuf_v1_send_modifier(r, format, 0, 0);  // LINEAR
  }
}

// ── surfaces ──
struct Surface {
  wl_resource* pending = nullptr;  // attached, not committed
  wl_resource* shown = nullptr;
  wl_listener pending_gone{}, shown_gone{};
};
Surface* surface_of(wl_resource* r) {
  return static_cast<Surface*>(wl_resource_get_user_data(r));
}
void forget_pending(wl_listener* l, void*) {
  Surface* s = wl_container_of(l, s, pending_gone);
  s->pending = nullptr;
  wl_list_remove(&l->link);
  wl_list_init(&l->link);
}
void forget_shown(wl_listener* l, void*) {
  Surface* s = wl_container_of(l, s, shown_gone);
  s->shown = nullptr;
  wl_list_remove(&l->link);
  wl_list_init(&l->link);
}
void hold(wl_resource** slot, wl_listener* l, wl_resource* buffer) {
  wl_list_remove(&l->link);
  wl_list_init(&l->link);
  *slot = buffer;
  if (buffer != nullptr)
    wl_resource_add_destroy_listener(buffer, l);
}
void surface_attach(wl_client*,
                    wl_resource* r,
                    wl_resource* buffer,
                    int32_t,
                    int32_t) {
  Surface* s = surface_of(r);
  hold(&s->pending, &s->pending_gone, buffer);
}
void surface_damage(wl_client*,
                    wl_resource*,
                    int32_t,
                    int32_t,
                    int32_t,
                    int32_t) {}
void surface_region(wl_client*, wl_resource*, wl_resource*) {}
void surface_int(wl_client*, wl_resource*, int32_t) {}
void callback_gone(wl_resource* r) {
  wl_list_remove(wl_resource_get_link(r));
}
void surface_frame(wl_client* c, wl_resource* r, uint32_t id) {
  wl_resource* cb = wl_resource_create(c, &wl_callback_interface, 1, id);
  wl_resource_set_implementation(cb, nullptr, nullptr, callback_gone);
  if (r == g_window)
    wl_list_insert(g_frames.prev, wl_resource_get_link(cb));
  else
    wl_list_init(wl_resource_get_link(cb));
}
void surface_commit(wl_client*, wl_resource* r) {
  if (r != g_window)
    return;
  Surface* s = surface_of(r);
  if (s->pending != nullptr) {
    wl_resource* const buffer = s->pending;
    hold(&s->pending, &s->pending_gone, nullptr);
    if (s->shown != nullptr && s->shown != buffer)
      wl_buffer_send_release(s->shown);
    hold(&s->shown, &s->shown_gone, buffer);
    const int height = static_cast<int>(
        reinterpret_cast<intptr_t>(wl_resource_get_user_data(buffer)));
    if (height != g_height)
      say("drawn", height);
    g_height = height;
    g_mapped = true;
  } else if (!g_mapped && g_height == 0) {
    g_height = -1;  // once
    configure(kFull);
  }
  if (g_mapped && !g_entered && g_text_input != nullptr) {
    g_entered = true;
    zwp_text_input_v3_send_enter(g_text_input, r);
  }
  if (wl_list_empty(&g_frames) == 0)
    wl_event_source_timer_update(g_frame_timer, 16);
}
const struct wl_surface_interface surface_impl = [] {
  struct wl_surface_interface i{};
  i.destroy = destroy;
  i.attach = surface_attach;
  i.damage = surface_damage;
  i.frame = surface_frame;
  i.set_opaque_region = surface_region;
  i.set_input_region = surface_region;
  i.commit = surface_commit;
  i.set_buffer_transform = surface_int;
  i.set_buffer_scale = surface_int;
  i.damage_buffer = surface_damage;
  return i;
}();
void surface_gone(wl_resource* r) {
  Surface* s = surface_of(r);
  wl_list_remove(&s->pending_gone.link);
  wl_list_remove(&s->shown_gone.link);
  delete s;
  if (r == g_window)
    g_window = nullptr;
}

void region_rect(wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {
}
const struct wl_region_interface region_impl = {destroy, region_rect,
                                                region_rect};
void create_surface(wl_client* c, wl_resource* r, uint32_t id) {
  auto* s = new Surface();
  s->pending_gone.notify = forget_pending;
  s->shown_gone.notify = forget_shown;
  wl_list_init(&s->pending_gone.link);
  wl_list_init(&s->shown_gone.link);
  wl_resource* res = wl_resource_create(c, &wl_surface_interface,
                                        wl_resource_get_version(r), id);
  wl_resource_set_implementation(res, &surface_impl, s, surface_gone);
}
void create_region(wl_client* c, wl_resource*, uint32_t id) {
  wl_resource* r = wl_resource_create(c, &wl_region_interface, 1, id);
  wl_resource_set_implementation(r, &region_impl, nullptr, nullptr);
}
const struct wl_compositor_interface compositor_impl = {create_surface,
                                                        create_region};

// ── the window ──
void toplevel_parent(wl_client*, wl_resource*, wl_resource*) {}
void toplevel_text(wl_client*, wl_resource*, const char*) {}
void toplevel_size(wl_client*, wl_resource*, int32_t, int32_t) {}
void toplevel_plain(wl_client*, wl_resource*) {}
void toplevel_output(wl_client*, wl_resource*, wl_resource*) {}
const struct xdg_toplevel_interface toplevel_impl = [] {
  struct xdg_toplevel_interface i{};
  i.destroy = destroy;
  i.set_parent = toplevel_parent;
  i.set_title = toplevel_text;
  i.set_app_id = toplevel_text;
  i.set_max_size = toplevel_size;
  i.set_min_size = toplevel_size;
  i.set_maximized = toplevel_plain;
  i.unset_maximized = toplevel_plain;
  i.set_fullscreen = toplevel_output;
  i.unset_fullscreen = toplevel_plain;
  i.set_minimized = toplevel_plain;
  return i;
}();
void toplevel_gone(wl_resource*) {
  g_toplevel = nullptr;
}
void get_toplevel(wl_client* c, wl_resource* r, uint32_t id) {
  g_toplevel = wl_resource_create(c, &xdg_toplevel_interface,
                                  wl_resource_get_version(r), id);
  wl_resource_set_implementation(g_toplevel, &toplevel_impl, nullptr,
                                 toplevel_gone);
}
void window_geometry(wl_client*,
                     wl_resource*,
                     int32_t,
                     int32_t,
                     int32_t,
                     int32_t) {}
void ack_configure(wl_client*, wl_resource*, uint32_t) {}
const struct xdg_surface_interface xdg_surface_impl = {
    destroy, get_toplevel, nullptr, window_geometry, ack_configure};
void xdg_surface_gone(wl_resource*) {
  g_xdg_surface = nullptr;
}
void get_xdg_surface(wl_client* c,
                     wl_resource* r,
                     uint32_t id,
                     wl_resource* surface) {
  g_window = surface;
  g_xdg_surface = wl_resource_create(c, &xdg_surface_interface,
                                     wl_resource_get_version(r), id);
  wl_resource_set_implementation(g_xdg_surface, &xdg_surface_impl, nullptr,
                                 xdg_surface_gone);
}
void pong(wl_client*, wl_resource*, uint32_t) {}
const struct xdg_wm_base_interface wm_base_impl = {destroy, nullptr,
                                                   get_xdg_surface, pong};

// ── the text input ──
void ti_enable(wl_client*, wl_resource*) {
  g_enable = true;
  g_disable = false;
}
void ti_disable(wl_client*, wl_resource*) {
  g_disable = true;
  g_enable = false;
}
void ti_text(wl_client*, wl_resource*, const char*, int32_t, int32_t) {}
void ti_cause(wl_client*, wl_resource*, uint32_t) {}
void ti_type(wl_client*, wl_resource*, uint32_t, uint32_t purpose) {
  say("purpose", static_cast<int>(purpose));
}
void ti_rect(wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {}
#ifdef ZWP_TEXT_INPUT_V3_SHOW_INPUT_PANEL_SINCE_VERSION
void ti_actions(wl_client*, wl_resource*, wl_array*) {}
void ti_show(wl_client*, wl_resource*) {
  g_panel = true;
}
void ti_hide(wl_client*, wl_resource*) {}
#endif
void ti_commit(wl_client*, wl_resource*) {
  if (g_enable && g_miss) {
    g_miss = g_panel = false;
    say("keyboard request missed, window", g_height);
  } else if (g_enable) {
#ifdef ZWP_TEXT_INPUT_V3_SHOW_INPUT_PANEL_SINCE_VERSION
    say(g_panel ? "panel asked for, version" : "panel not asked for, version",
        wl_resource_get_version(g_text_input));
    g_panel = false;
#endif
    say("keyboard up, window", g_height);
    ++g_times_up;
    wl_event_source_timer_update(g_shrink_timer, 40);
  } else if (g_disable) {
    say("keyboard away, window", g_height);
    wl_event_source_timer_update(g_shrink_timer, 0);
    if (g_height == kSmall && g_times_up < 3)
      configure(kFull);
  } else if (g_panel) {
    g_panel = false;
    say("panel asked for again, window", g_height);
  }
  g_enable = g_disable = false;
}
const struct zwp_text_input_v3_interface ti_impl = {
    destroy,    ti_enable, ti_disable, ti_text,
    ti_cause,   ti_type,   ti_rect,    ti_commit,
#ifdef ZWP_TEXT_INPUT_V3_SHOW_INPUT_PANEL_SINCE_VERSION
    ti_actions, ti_show,   ti_hide,
#endif
};
void ti_gone(wl_resource*) {
  g_text_input = nullptr;
}
void get_text_input(wl_client* c, wl_resource* r, uint32_t id, wl_resource*) {
  g_text_input = wl_resource_create(c, &zwp_text_input_v3_interface,
                                    wl_resource_get_version(r), id);
  wl_resource_set_implementation(g_text_input, &ti_impl, nullptr, ti_gone);
}
const struct zwp_text_input_manager_v3_interface ti_manager_impl = {
    destroy, get_text_input};

const struct wl_seat_interface seat_impl = {nullptr, nullptr, nullptr, destroy};

template <const wl_interface* Interface, const auto* Impl>
void bind(wl_client* c, void*, uint32_t version, uint32_t id) {
  wl_resource* r =
      wl_resource_create(c, Interface, static_cast<int>(version), id);
  wl_resource_set_implementation(r, Impl, nullptr, nullptr);
  if constexpr (Interface == &wl_seat_interface)
    wl_seat_send_capabilities(r, 0);
}

int on_timeout(void*) {
  std::fprintf(stderr, "keyboard-compositor: out of time\n");
  wl_display_terminate(g_display);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  g_miss = argc > 2 && std::strcmp(argv[2], "miss") == 0;
  wl_list_init(&g_frames);
  g_display = wl_display_create();
  if (g_display == nullptr ||
      wl_display_add_socket(g_display, argc > 1 ? argv[1] : "a4l-keyboard") !=
          0) {
    std::fprintf(stderr, "keyboard-compositor: no socket\n");
    return 1;
  }
  wl_display_init_shm(g_display);
  wl_global_create(g_display, &wl_compositor_interface, 4, nullptr,
                   bind<&wl_compositor_interface, &compositor_impl>);
  wl_global_create(g_display, &xdg_wm_base_interface, 1, nullptr,
                   bind<&xdg_wm_base_interface, &wm_base_impl>);
  wl_global_create(g_display, &wl_seat_interface, 5, nullptr,
                   bind<&wl_seat_interface, &seat_impl>);
  wl_global_create(g_display, &zwp_linux_dmabuf_v1_interface, 3, nullptr,
                   bind_dmabuf);
  wl_global_create(
      g_display, &zwp_text_input_manager_v3_interface,
      zwp_text_input_manager_v3_interface.version, nullptr,
      bind<&zwp_text_input_manager_v3_interface, &ti_manager_impl>);
  wl_event_loop* loop = wl_display_get_event_loop(g_display);
  g_shrink_timer = wl_event_loop_add_timer(loop, on_shrink, nullptr);
  g_frame_timer = wl_event_loop_add_timer(loop, on_frame, nullptr);
  wl_event_source_timer_update(
      wl_event_loop_add_timer(loop, on_timeout, nullptr), 90000);
  std::printf("keyboard-compositor: ready\n");
  std::fflush(stdout);
  wl_display_run(g_display);
  wl_display_destroy_clients(g_display);
  wl_display_destroy(g_display);
  return 0;
}
