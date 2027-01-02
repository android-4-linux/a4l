// SPDX-License-Identifier: Apache-2.0
// Provenance: plan.md §2, ADR-6, Addendum A02 (windowing via
// wayland-cxx-scanner). Android SDK ViewRootImpl/Surface docs (behavioral). No
// GPL-3.0 sources.
#ifndef ACL_WM_PRESENT_H
#define ACL_WM_PRESENT_H

// The windowing seam: present an acl::gfx::Surface (a software ARGB_8888 frame
// produced by the View traversal) to a Wayland compositor. This is the narrow,
// wcs-free boundary the rest of a4l sees; the wcs/CRTP/xdg-shell machinery
// lives entirely in wayland_presenter.cpp and is compiled only when wcs +
// wayland-client are available (ACL_HAVE_WCS). Without them, present_surface()
// reports the gap via the stub. Continuous presentation (Choreographer on
// wp_presentation, damage, multi-buffering) builds on this one-frame primitive.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "acl_config.h"  // ACL_HAVE_VULKAN / ACL_HAVE_WCS
#include "gfx/gfx.h"
#include "wm/live_stack.h"
#if ACL_HAVE_VULKAN
#include "gfx/gfx_vk.h"  // gfx::DmabufFrame
#endif

namespace acl::wm {

// True if a Wayland presentation backend is compiled in AND a compositor is
// reachable (WAYLAND_DISPLAY connects). Cheap; used to decide whether to
// present.
bool wayland_available() noexcept;

// A Choreographer-style frame producer. Called once per compositor frame tick
// (wl_surface.frame) with the frame's target time on the presentation clock
// (nanoseconds, vsync-aligned via wp_presentation feedback — the analogue of
// Choreographer.FrameCallback's frameTimeNanos) and a monotonically increasing
// index. Draw the frame into `surface`; return true to present it, false to end
// the loop (like removing the frame callback).
using FrameCallback = std::function<bool(gfx::Surface& surface,
                                         std::uint64_t frame_time_ns,
                                         std::uint64_t frame_index)>;

// A pointer/touch input from the compositor (wl_pointer, wl_touch), delivered
// to the app as the native side of an android.view.MotionEvent. Coordinates are
// surface-local logical pixels. Down = button pressed, Up = released, Move =
// motion while down. A second finger comes with PointerDown and goes with
// PointerUp; Cancel ends a gesture the compositor took.
struct PointerInput {
  enum class Action { Down, Move, Up, PointerDown, PointerUp, Cancel };
  struct Contact {
    std::int32_t id;  // the pointer id the app sees
    float x;
    float y;
  };
  static constexpr std::size_t kMaxContacts = 10;

  Action action;
  float x;  // of the finger that came, went or is first
  float y;
  // A touchscreen's fingers: how many are down (with the one that goes), which
  // of them `action` is about, and each. A mouse has none.
  std::uint8_t count = 0;
  std::uint8_t index = 0;
  std::array<Contact, kMaxContacts> contacts{};
  // When the compositor says it was, in milliseconds on a clock that is its own
  // affair (CLOCK_MONOTONIC in practice). 0: it is not known.
  std::uint32_t time_ms = 0;
};
// A key from the compositor (wl_keyboard), delivered as the native side of an
// android.view.KeyEvent. `keycode` is the Linux evdev scancode; `keysym` is the
// xkb keysym (0 if no keymap). The app-facing Android keycode is mapped
// downstream.
struct KeyInput {
  enum class Action { Down, Up };
  Action action;
  std::uint32_t keycode;  // Linux evdev (KEY_A, KEY_ENTER, …)
  std::uint32_t keysym;   // xkb keysym, or 0
};
// Text from the compositor's IME (zwp_text_input_v3). `preedit` distinguishes a
// composing update (preedit_string -> InputConnection.setComposingText) from a
// final commit (commit_string -> InputConnection.commitText). `cursor` is the
// new cursor position passed to the InputConnection call.
struct TextInput {
  std::string text;
  bool preedit;
  int cursor;
};
// The IME requests deletion of text around the cursor
// (zwp_text_input_v3.delete_surrounding_text ->
// InputConnection.deleteSurroundingText).
struct DeleteSurroundingText {
  std::uint32_t before;  // bytes before the cursor
  std::uint32_t after;   // bytes after the cursor
};
using InputEvent =
    std::variant<PointerInput, KeyInput, TextInput, DeleteSurroundingText>;
// Called (on the present thread) when an input event arrives. May be empty.
using InputCallback = std::function<void(const InputEvent&)>;

// Run a continuous present loop driven by wl_surface.frame (the vsync tick)
// with wp_presentation timing feedback — the native analogue of Android's
// Choreographer posting FrameCallbacks each vsync. Double-buffered. Presents
// until `render` returns false, `max_frames` frames have been shown (0 =
// unbounded), or the toplevel closes. Returns true on a clean stop. `want_ime`
// requests text input (zwp_text_input_v3) on the surface — enabled when the
// app's focused view provides an InputConnection; committed text arrives as a
// TextInput via the input callback.
bool present_loop(int width,
                  int height,
                  std::string_view title,
                  std::string_view app_id,
                  const FrameCallback& render,
                  const InputCallback& input,
                  bool want_ime = false,
                  std::uint64_t max_frames = 0) noexcept;

// Present one frame: connect to the compositor, create an xdg_toplevel titled
// `title`/`app_id`, upload `surface`'s pixels into a wl_shm buffer, commit, and
// block until the compositor confirms the frame (wl_surface.frame callback) or
// `timeout_ms` elapses. Returns true when the frame was shown. A one-shot
// present (the surface is torn down on return) — enough to prove the seam and
// to snapshot.
bool present_surface(const gfx::Surface& surface,
                     std::string_view title,
                     std::string_view app_id,
                     int timeout_ms = 3000) noexcept;

// Query the compositor's current display metrics from wl_output: the active
// mode's pixel dimensions, and the output's scale in 120ths, the unit of
// wp_fractional_scale_v1 (120 is one). The scale is the mode over the output's
// size in the compositor's own units (xdg-output's logical size), which is
// how a fractional scale shows before any surface exists; where the compositor
// has no xdg-output, it is wl_output's integer scale. Connects, reads one
// wl_output, and disconnects (a throwaway connection, so it can run before the
// app's lifecycle to seed android.view.Display). Returns false when no
// backend/compositor/wl_output is available, leaving the outputs untouched.
bool query_display(int& width, int& height, int& scale_120) noexcept;

// The scale a presenter draws at, in 120ths: buffer pixels for each unit of
// the surface's own coordinates. Set once, from query_display, before a
// presenter is opened. A presenter that hears of another scale while it is up
// takes it (IPresenter::take_scale), and its caller sets this and the app's
// density again. 120 until set; a value outside 60 to 1200 is taken as 120.
void set_display_scale(int scale_120) noexcept;
int display_scale() noexcept;

// The turn the app asked to be shown at: a wl_output.transform value, 0 for
// none (window_rotation.h). A presenter follows it where its window is one
// that may be turned, and reports the turned size from take_resize. Set from
// the app's main thread, which is the presenter's.
void set_rotation_wanted(int transform) noexcept;
int rotation_wanted() noexcept;

// Whether the app asked for its system bars to be hidden (an immersive game,
// a video played full screen). A presenter then asks the compositor for a
// fullscreen window where window_rotation.h's fullscreen_for() says so.
void set_fullscreen_wanted(bool wanted) noexcept;
bool fullscreen_wanted() noexcept;

// Whether the app asked for the screen to stay on (FLAG_KEEP_SCREEN_ON, a
// video's View.setKeepScreenOn). A presenter follows it when its window is
// made and in follow_keep_screen_on.
void set_keep_screen_on(bool wanted) noexcept;
bool keep_screen_on() noexcept;

// Says how many pixels wide or high a window may be, 0 for no limit, given the
// larger of the two it would have. A window over the limit is drawn at a
// smaller scale, and the compositor brings it to its size (take_scale).
using WindowLimitFn = int (*)(int pixels);
void set_window_limit(WindowLimitFn fn) noexcept;
int window_limit(int pixels) noexcept;

#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
// The GPU present path (P2.4/V2b): present a Ganesh-Vulkan-rendered frame to
// the compositor as a Linux dma-buf via zwp_linux_dmabuf_v1 — the pixels reach
// the compositor without a wl_shm copy, and a scanout-capable modifier lets it
// promote the surface onto a hardware plane. Patterned after wcs's
// skia-vulkan-dmabuf example.

// Produce the frame to present, given the compositor's advertised DRM modifiers
// for the target format (XRGB8888). The producer picks the modifier-tiled
// direct path (Skia renders straight into the dma-buf) when one qualifies, else
// the linear fallback. The returned DmabufFrame's fd is borrowed (owned by the
// producer's VkRenderTarget).
using DmabufRenderFn =
    std::function<bool(const std::vector<std::uint64_t>& advertised_modifiers,
                       gfx::DmabufFrame* out)>;

// Bind zwp_linux_dmabuf_v1, learn the compositor's advertised modifiers, call
// `render` to produce a dma-buf frame, build a wl_buffer from it (create_params
// → add per plane → create_immed), and present it under an xdg_toplevel titled
// `title`/`app_id`. Presents `frames` frames (0 = until the toplevel closes);
// the same frame is re-attached each tick for now (static present). Returns
// true on a clean run.
bool present_dmabuf(const DmabufRenderFn& render,
                    std::string_view title,
                    std::string_view app_id,
                    int frames) noexcept;

// A per-frame dma-buf producer for the animated GPU present loop (S4b): called
// once per vsync tick with the presenter-chosen `buffer_index` (which of the
// producer's ping-pong dma-buf images to render into — the presenter guarantees
// that image is free, i.e. the compositor has released it), the compositor's
// advertised XRGB8888 modifiers, the frame's vsync-aligned time (ns;
// Choreographer's frameTimeNanos), and a monotonically increasing index. Render
// the frame GPU-native into image `buffer_index` (begin_frame → View.draw →
// end_frame(buffer_index)) and return its descriptor in `out`. Each
// buffer_index maps to a stable fd/layout, so the presenter builds one
// wl_buffer per index and reuses it. Return false to end the loop (the analogue
// of removing the frame callback).
using DmabufFrameFn =
    std::function<bool(int buffer_index,
                       const std::vector<std::uint64_t>& advertised_modifiers,
                       std::uint64_t frame_time_ns,
                       std::uint64_t frame_index,
                       gfx::DmabufFrame* out)>;

// Run a continuous dma-buf present loop driven by wl_surface.frame (vsync),
// calling `render` each tick to produce the next GPU-native frame into a free
// ping-pong buffer and presenting it under an xdg_toplevel titled
// `title`/`app_id`. Double-buffered: the next frame renders into the buffer the
// compositor has released (tracked via wl_buffer.release) while it holds the
// other, so the frame-callback/release cycle keeps flowing. `input` (may be
// empty) delivers pointer/key/IME events. Presents until `render` returns
// false, `max_frames` frames are shown (0 = unbounded), or the toplevel closes.
// Returns true on a clean stop.
bool present_dmabuf_loop(int width,
                         int height,
                         std::string_view title,
                         std::string_view app_id,
                         const DmabufFrameFn& render,
                         const InputCallback& input,
                         bool want_ime = false,
                         std::uint64_t max_frames = 0) noexcept;

// ── Looper-driven present (approach A)
// ────────────────────────────────────────────── The self-contained
// present_dmabuf_loop above owns its own poll() loop, so it can only service
// Wayland — it never runs the Android main Looper, and Handler-posted async
// work (Jetpack Compose's recomposer, coroutines, animations) starves.
// IPresenter breaks the loop into primitives so the *Android Looper* can own
// dispatch instead: the caller registers fd()/repeat_fd() with the
// MessageQueue, drives frames from the real Choreographer (vsync clocked by
// wp_presentation via frame_time_ns()), and runs the traversal + submit() as a
// CALLBACK_TRAVERSAL — ordered after Compose recomposition, exactly like
// ViewRootImpl.performTraversals. See docs/looper-driven-present.md.
//
// All methods run on the thread that called presenter_open (the app main
// thread); the object is not thread-safe. Double-buffered (ping-pong dma-buf)
// like the loop path.
class IPresenter {
 public:
  virtual ~IPresenter() = default;

  // The Wayland connection fd — register with the MessageQueue; call dispatch()
  // when readable.
  virtual int fd() noexcept = 0;
  // The wl_keyboard repeat timerfd (-1 if no keyboard) — register too;
  // dispatch_repeat() on tick.
  virtual int repeat_fd() noexcept = 0;
  // Drain queued Wayland events (input, xdg configure, wl_surface.frame,
  // wl_buffer.release, wp_presentation feedback) without blocking, then flush.
  // Returns false once the toplevel closes.
  virtual bool dispatch() noexcept = 0;
  // Service one key-repeat tick (call when repeat_fd() is readable).
  virtual void dispatch_repeat() noexcept = 0;

  // True when the compositor is ready for the next frame: configured, a
  // wl_surface.frame tick is pending, and a ping-pong buffer is free. The
  // driver gates vsync delivery on this.
  virtual bool ready() const noexcept = 0;
  // Where ready() is false only for want of a frame callback that may never
  // come, the nanoseconds after which it turns true without one; else 0. The
  // driver asks again then.
  virtual std::uint64_t ready_in_ns() const noexcept { return 0; }
  // The free ping-pong buffer index to render into this frame (-1 if none) —
  // pass to the GPU end_frame so the produced dma-buf lands in the buffer the
  // compositor has released.
  virtual int next_buffer() const noexcept = 0;
  // Every free ping-pong buffer, bit i for slot i. next_buffer() is its lowest
  // set bit. The split proxy (wm/split_present.h) mirrors this so it can pick
  // the next slot itself between a submit and the broker's next report.
  virtual std::uint32_t free_mask() const noexcept {
    const int next = next_buffer();
    return next >= 0 && next < 32 ? 1u << next : 0;
  }
  // The vsync-aligned frame time (ns, CLOCK_MONOTONIC whatever clock the
  // compositor presents on; Choreographer.frameTimeNanos) for the next frame.
  virtual std::uint64_t frame_time_ns() const noexcept = 0;
  // The frame time the next submitted frame was drawn for, for ACL_FRAME_STATS
  // (motion_stats.h).
  virtual void set_content_time(std::uint64_t ns) noexcept { (void)ns; }
  // The most recent wp_presentation feedback: the real time the last frame
  // lit up (ns, CLOCK_MONOTONIC, the base for Chromium's base::TimeTicks), its
  // refresh interval (ns), and the WP_PRESENTATION_FEEDBACK_KIND_* flags. For
  // feeding TRUE present timing to an embedded client compositor (e.g.
  // WebView's Viz, whose output device otherwise reports draw-time
  // TimeTicks::Now() with a zero interval). Returns false until a frame has
  // been presented. Default false (GL/stub).
  virtual bool last_present_feedback(std::uint64_t* present_ns,
                                     std::uint32_t* refresh_ns,
                                     std::uint32_t* flags) const noexcept {
    (void)present_ns;
    (void)refresh_ns;
    (void)flags;
    return false;
  }
  // The compositor's advertised XRGB8888 DRM modifiers (for the GPU begin_frame
  // tiled path).
  virtual const std::vector<std::uint64_t>& modifiers() const noexcept = 0;

  // Present the produced dma-buf `frame` (rendered into next_buffer()'s image):
  // build its wl_buffer once, arm the next wl_surface.frame callback, attach +
  // damage + commit + flush. `slot` pins the ping-pong slot the frame was
  // rendered into (from next_buffer()); pass it so the wl_buffer↔dma-buf
  // pairing stays fixed. When producer and consumer are decoupled (deferred
  // RenderThread), free_slot() at submit time can differ from the rendered
  // slot, which — because each slot's wl_buffer is bound to the fd it was first
  // built with — would present a stale buffer (flicker). -1 keeps the legacy
  // free_slot() behavior for callers that submit in the same tick.
  virtual bool submit(const gfx::DmabufFrame& frame,
                      int slot = -1) noexcept = 0;

  // The producer has put a frame on the toplevel itself: a Vulkan swapchain
  // on gl_surface(), whose driver attaches the buffer and commits. Do what
  // submit() does around a frame without attaching one: fit the surface to
  // `width` x `height`, arm the next wl_surface.frame callback and the
  // presentation feedback, and commit. From then on keepalive() does the same
  // without a buffer. False where the presenter has no such mode.
  virtual bool submit_external(int /*width*/, int /*height*/) noexcept {
    return false;
  }
  // Called before a producer that may own the surface presents a frame: asks
  // for the next wl_surface.frame callback and the presentation feedback now,
  // without a commit, so that they ride the producer's commit, which has a
  // buffer. A compositor need not repaint for a commit that has none (Weston 15
  // does not), and a callback asked for after the producer's commit then never
  // comes. submit_external() that follows does not ask again.
  virtual void arm_external() noexcept {}

  // Keep the vsync loop alive when a frame is DROPPED (the traversal threw, or
  // the GPU could not begin/end a frame, so submit() didn't run). Re-arm the
  // next wl_surface.frame callback and re-commit the last buffer without
  // producing a new one — the last good frame stays on screen and the
  // compositor keeps ticking. Forward progress is otherwise gated entirely on
  // submit() arming frame-done, so a single dropped frame would stall the loop
  // forever. Returns false if there is nothing to keep alive yet (no frame ever
  // committed) or the toplevel closed.
  virtual bool keepalive() noexcept = 0;

  // True once the compositor/user has closed the toplevel.
  virtual bool closed() const noexcept = 0;

  // Block the calling thread until ready() or closed(), or `timeout_ms`
  // passes; returns ready(). For a render thread that is not the thread
  // dispatching this presenter and wants to pace itself to the compositor,
  // as a swap interval of one does. The default does not wait: a presenter
  // whose state only changes inside dispatch() on the caller's own thread
  // has nothing to wait for.
  virtual bool wait_ready(int /*timeout_ms*/) noexcept { return ready(); }

  // ── GL mode (Mesa owns buffers/commit)
  // ────────────────────────────────────────────── For a native-GL app
  // (Flutter), Mesa renders + commits the toplevel wl_surface itself (inside
  // eglSwapBuffers), so a4l allocates no dma-buf and never calls submit(). a4l
  // still owns the Looper (fd()/dispatch()) and the vsync clock: it hands out
  // the raw wl_display + wl_surface to build the GL device on, arms
  // wp_presentation feedback for Mesa's commits (so frame_time_ns() tracks
  // them), and waits for the first xdg configure before the GL device is
  // created. Defaults are the non-GL behavior.
  virtual void* gl_display() noexcept {
    return nullptr;
  }  // raw wl_display* for the GlDevice
  virtual void* gl_surface() noexcept {
    return nullptr;
  }  // toplevel wl_surface* Mesa renders into
  virtual void arm_present() noexcept {
  }  // request wp_presentation feedback for the next commit
  virtual bool wait_configured(int /*timeout_ms*/) noexcept {
    return true;
  }  // pump until first configure
  // Takes the window off the screen and keeps everything else: the
  // connection, the surface, what renders into it. For an app that asked to
  // be moved to the back (Activity.moveTaskToBack) and runs on. Nothing may be
  // drawn to the surface until show_window. False where the shell has no way
  // to do it; the window then stays.
  virtual bool hide_window() noexcept { return false; }
  // Puts the window back and waits for the compositor to say at what size.
  // False if it did not within a while.
  virtual bool show_window() noexcept { return false; }
  // Takes up what set_keep_screen_on was last given. The app's main thread.
  virtual void follow_keep_screen_on() noexcept {}
  // Give up an id the compositor holds for every client at once (ivi-shell's
  // surface id), so that another window of this process can take it. The
  // surface itself stays, without a role, so a GL device made on this
  // presenter's display goes on working. No-op where the shell has no such
  // id (xdg-shell).
  virtual void release_shell_id() noexcept {}
  // A size the compositor has asked the toplevel to take since the last
  // call, other than the one the surface opened at: true once per change,
  // with the size in surface units. The first size given counts (a tile). The
  // caller resizes to it: the GL path its window, the View-tree path its
  // frames, with a configuration change for the app. One that does not ask
  // keeps its own size. Present thread.
  virtual bool take_resize(int* /*width*/, int* /*height*/) noexcept {
    return false;
  }
  // A scale the compositor wants the window drawn at, other than the one it
  // is drawn at: true once per change, with the scale in 120ths. The
  // presenter draws at it from then on, and the next take_resize reports the
  // buffer's new size. The caller gives the app the density of the new scale.
  // Present thread.
  virtual bool take_scale(int* /*scale_120*/) noexcept { return false; }

  // The modifiers the compositor advertises for `drm_format`, in any role.
  // The video plane's formats are not the toplevel's, so modifiers() does
  // not answer for them. Empty: the format cannot be shown. Present thread.
  virtual std::vector<std::uint64_t> modifiers_for(
      std::uint32_t /*drm_format*/) const noexcept {
    return {};
  }

  // True once a video frame of `drm_format` has been turned away because the
  // compositor does not advertise it (or the frame's modifier for it). The
  // producer then sends another format: see gfx::VideoConverter. Any thread.
  virtual bool video_refused(std::uint32_t /*drm_format*/) const noexcept {
    return false;
  }

  // Video HW-plane path: present a decoded video frame (a distinct dma-buf per
  // frame) DIRECTLY on a wl_subsurface under the app's surface at the given
  // on-screen rect — the compositor scans it out on a DRM overlay plane
  // (YUV→RGB + scaling), zero-copy/zero-CPU. Thread-safe: may be called from
  // the decode thread; the presenter marshals the frame to its own Wayland
  // thread. `x,y` are the plane's top-left in the app surface's coords; `w,h`
  // its on-screen size. Default no-op for presenters without a subsurface path.
  virtual void present_video(const gfx::DmabufFrame& /*frame*/,
                             int /*x*/,
                             int /*y*/,
                             int /*w*/,
                             int /*h*/) noexcept {}
  // Frames given to present_video that were committed to the compositor: one
  // replaced by the next before its turn, or dropped, is not among them. Any
  // thread. Negative for a presenter that does not count them.
  virtual std::int64_t video_shown() const noexcept { return -1; }
  virtual void hide_video() noexcept {
  }  // detach the video plane's buffer. Default no-op.
  // Position the video plane at the on-screen bounds of the app's video View
  // (SurfaceView), in the app surface's coordinates. Overrides the decode-side
  // geometry (which is the encoded buffer size at origin). `w,h` are the View's
  // on-screen size (for future wp_viewport scaling). Default no-op.
  virtual void set_video_bounds(int /*x*/,
                                int /*y*/,
                                int /*w*/,
                                int /*h*/) noexcept {}
  // Whether the video plane is stacked over the app's surface, and not under
  // it. A SurfaceView that asks to be over its window (setZOrderOnTop) is
  // shown so: what is clear in its picture shows the window, and nothing of
  // the window is punched out for it. Takes effect with the next frame put on
  // the plane. Default no-op: the plane stays under.
  virtual void set_video_on_top(bool /*on_top*/) noexcept {}
  // An eventfd the decode thread signals after stashing a video frame, so the
  // present loop wakes to commit it WITHOUT depending on UI frames or input
  // events (otherwise idle-UI video freezes until the next mouse move). The
  // loop epolls this fd and calls pump_video() on it. -1 if unsupported.
  virtual int video_wake_fd() const noexcept { return -1; }
  // Present-thread: drain the eventfd + commit any pending video frame + flush.
  // Default no-op.
  // False once the toplevel closes.
  virtual bool pump_video() noexcept { return true; }
  // Activity transition (decor swap): hide the video plane and mark the
  // toplevel fully opaque again, so the new screen isn't left with a stale
  // video frame or an empty opaque-region hole. Default no-op.
  virtual void reset_video_overlay() noexcept {}

  // IME: show/hide the compositor's text-input (zwp_text_input_v3) on the
  // toplevel, driven by the app's android.view.InputMethodManager show/hide (a
  // focused text field). Default no-op for presenters without a text-input
  // binding. Called on the present/looper thread (approach A).
  virtual void set_ime_visible(bool /*visible*/) noexcept {}
  // The keyboard is wanted and was asked for, and is asked for again: the app
  // asked once more, as a text field does on every tap (the user may have put
  // the keyboard away), or, with `no_answer`, nothing seems to have come of it.
  // Same thread. No effect while the keyboard is hidden.
  virtual void ask_ime_again(bool /*no_answer*/) noexcept {}
  // What the focused field takes, an android.text.InputType: the compositor's
  // keyboard shows a number pad for a phone number. Same thread. Kept while
  // the keyboard is hidden.
  virtual void set_ime_type(std::uint32_t /*input_type*/) noexcept {}

  // Put UTF-8 text on the compositor's clipboard (wl_data_device
  // set_selection), so a Share / ClipboardManager.setPrimaryClip from the app
  // reaches the host and can be pasted into other programs. Default no-op for
  // presenters/compositors without a wl_data_device_manager.
  virtual void set_clipboard(const std::string& /*utf8*/) noexcept {}
};

// The app's newest open window, for routing decoded VIDEO frames to its HW
// plane (present_video) from the media/decode side without threading the
// session pointer through. Empty when none is open. The window stays open
// while the result is held: hold it for the call only. The runtime adds a
// window's presenter when it opens (PresentDriver.nOpen), and removes it
// before it destroys it, which waits for the callers that hold it.
LiveStack<IPresenter>::Ref active_video_presenter();
void add_video_presenter(IPresenter* p);
void remove_video_presenter(const IPresenter* p);

// Whether the video plane has been given to something that is not a decoder: a
// SurfaceView an engine draws GL into (the runtime's GlPlane). A decoder's
// pictures are kept off the plane meanwhile. There is one plane, and a player
// that is still decoding for a screen that has gone would put its picture over
// the engine's. Thread-safe.
bool video_plane_taken() noexcept;
void set_video_plane_taken(bool taken) noexcept;

// The Surface (its native handle) of the SurfaceView that has the video plane;
// 0 when none has. A decoder's pictures go on the plane only while its own
// Surface is this one: an app may decode for several views, and for one whose
// surface is gone. Thread-safe.
std::int64_t video_plane_surface() noexcept;
void set_video_plane_surface(std::int64_t handle) noexcept;
// The view that had `handle` has no surface any more. Nothing changes where
// another view has the plane by now.
void clear_video_plane_surface(std::int64_t handle) noexcept;

// Connect to the compositor and create a titled xdg_toplevel, returning a
// presenter ready for its first frame (configured, one buffer free). `input`
// (may be empty) receives pointer/key/IME. Returns nullptr when no
// backend/compositor is available. Destroy to tear down + disconnect.
std::unique_ptr<IPresenter> presenter_open(int width,
                                           int height,
                                           std::string_view title,
                                           std::string_view app_id,
                                           InputCallback input,
                                           bool want_ime = false) noexcept;
#endif  // ACL_HAVE_VULKAN && ACL_HAVE_WCS

#if ACL_HAVE_WCS
// ── Externally-rendered (GL / Mesa-owned) present
// ─────────────────────────────────── The GLSurfaceView path: an app's GLThread
// renders with host Mesa (EGL_PLATFORM_WAYLAND) straight into the toplevel's
// wl_surface, so Mesa — not a4l — owns buffer allocation, attach, commit and
// the vsync throttle (all inside eglSwapBuffers). wm/ only creates the
// xdg_toplevel role and dispatches events, handing the caller the raw
// wl_display + wl_surface to build its GL device/window on. This keeps wm/ free
// of any EGL/GL types.
struct GlPresentHooks {
  // Called once after the first xdg configure, with a4l's wl_display, the
  // toplevel wl_surface, and the logical size — build the GlDevice/GlWindow
  // here. False aborts.
  std::function<bool(void* wl_display, void* wl_surface, int width, int height)>
      configure;
  // Called each loop iteration with a monotonically increasing frame index:
  // draw the GL frame and eglSwapBuffers (which commits + throttles to vsync).
  // False stops the loop.
  std::function<bool(std::uint64_t frame_index)> render;
  // Called on a compositor resize (xdg toplevel configure) with the new logical
  // size (may be empty). The caller resizes its wl_egl_window.
  std::function<void(int width, int height)> resize;
  // Called once when the loop ends, BEFORE a4l disconnects the wl_display (may
  // be empty). The caller MUST destroy its GL device/window here: they are EGL
  // objects built on this wl_display, so tearing them down after the display is
  // gone is a use-after-free.
  std::function<void()> teardown;
};

// Set up a titled xdg_toplevel and run an externally-rendered present loop:
// after the first configure, call hooks.configure so the caller can bind a Mesa
// GL window to the surface, then each iteration call hooks.render (GL draw +
// swap) while dispatching input and xdg events. Presents until render returns
// false, `max_frames` frames are shown (0 = unbounded), or the toplevel closes.
// `input` (may be empty) delivers pointer/key/IME. Clean stop -> true.
bool present_gl_loop(int width,
                     int height,
                     std::string_view title,
                     std::string_view app_id,
                     const GlPresentHooks& hooks,
                     const InputCallback& input,
                     std::uint64_t max_frames = 0) noexcept;
#endif  // ACL_HAVE_WCS

const char* module_name() noexcept;

}  // namespace acl::wm

#endif  // ACL_WM_PRESENT_H
