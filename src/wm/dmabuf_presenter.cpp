// SPDX-License-Identifier: Apache-2.0
// Provenance: plan.md §2, ADR-4/ADR-6, Addendum A02; wcs example
// skia-vulkan-dmabuf (Apache-2.0/MIT) — the zwp_linux_dmabuf_v1 present pattern
// (DmabufFeedback → modifiers → create_params/add/create_immed → wl_buffer) and
// the wcs wl/ framework (wl::DmabufFeedback, registry, xdg_shell). Android
// Surface/ViewRootImpl docs (behavioral). No GPL-3.0 sources.
//
// P2.4/V2b (wm side): present a Ganesh-Vulkan-rendered frame to the compositor
// as a Linux dma-buf, so pixels reach it without a wl_shm copy. A focused
// presenter kept separate from the mature shm wayland_presenter.cpp: bind
// zwp_linux_dmabuf_v1, learn the compositor's advertised modifiers, ask the
// producer (gfx VkRenderTarget, via the DmabufRenderFn) for a dma-buf frame
// (modifier-tiled direct or linear fallback), build a wl_buffer from it, and
// present it under an xdg_toplevel. Built only when wcs + Vulkan are both
// present (ACL_HAVE_WCS && ACL_HAVE_VULKAN).

#include "wm/idle_inhibit.h"
#include "wm/ime_content.h"
#include "wm/motion_stats.h"
#include "wm/ping_thread.h"
#include "wm/present.h"
#include "wm/present_clock.h"
#include "wm/shell_env.h"
#include "wm/split_present.h"
#include "wm/toplevel_bounds.h"
#include "wm/toplevel_export.h"
#include "wm/touch_pointer.h"
#include "wm/video_geometry.h"
#include "wm/window_rotation.h"

#if ACL_HAVE_WCS && ACL_HAVE_VULKAN

#include <sys/stat.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>  // getenv/strtoul (ACL_WL_SHELL shell selection)
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <wayland-client.h>

// Generated CRTP client headers (scanner output) — MUST precede the wl/
// framework.
#include "agl_shell_client.hpp"  // ACL_WL_SHELL=agl (AGL agl_shell)
#include "color_representation_v1_client.hpp"  // the video plane's YUV matrix and range
#include "fractional_scale_v1_client.hpp"  // the scale the compositor wants the window drawn at
#include "fullscreen_shell_client.hpp"  // ACL_WL_SHELL=simple (zwp_fullscreen_shell_v1)
#include "ivi_application_client.hpp"  // ACL_WL_SHELL=ivi (ivi-shell)
#include "linux_dmabuf_client.hpp"
#include "presentation_time_client.hpp"
#include "text_input_v3_client.hpp"  // WL_IME_BACKEND_TEXT_INPUT_V3 (IME)
#include "viewporter_client.hpp"  // wp_viewport: scale the video HW plane to its View bounds
#include "wayland_client.hpp"
#include "xdg_shell_client.hpp"

#include <wl/client_helpers.hpp>
#include <wl/cursor.hpp>  // wl::CursorManager (wl_pointer.set_cursor)
#include <wl/display.hpp>
#include <wl/dmabuf_feedback.hpp>  // wl::DmabufFeedback<App>, wl::FeedbackSnapshot
#include <wl/ime/backend.hpp>      // wl::ime::SelectedTextInput (text-input-v3)
#include <wl/ime/text_input_receiver.hpp>
#include <wl/keyboard.hpp>      // wl::KeyboardHandler (xkb keymap/repeat)
#include <wl/linux_dmabuf.hpp>  // must follow linux_dmabuf_client.hpp
#include <wl/pointer.hpp>       // wl::PointerHandler
#include <wl/present_feedback.hpp>
#include <wl/presentation.hpp>  // wl::PresentationManager<App>, wl::PresentFeedback
#include <wl/proxy_impl.hpp>
#include <wl/registry.hpp>
#include <wl/touch.hpp>  // wl::TouchHandler
#include <wl/wl_ptr.hpp>
#include <wl/xdg_shell.hpp>  // must follow xdg_shell_client.hpp

#include "log/log.h"

namespace acl::wm {
namespace {

using namespace wayland::client;
using namespace xdg_shell::client;
namespace dmabuf = linux_dmabuf_unstable_v1::client;
namespace vp = viewporter::client;
namespace fs = fractional_scale_v1::client;
namespace cr = color_representation_v1::client;

constexpr const char* kTag = "acl.wm.dmabuf";

// DRM_FORMAT_ARGB8888 == fourcc('A','R','2','4') — the alpha-capable 32-bit
// format the gfx dma-buf export uses (same BGRA layout as XRGB, alpha honored).
// Hardcoded so wm/ needn't pull in libdrm. Alpha lets the video SurfaceView
// hole-punch (transparent rect) reveal the wl_subsurface below.
constexpr std::uint32_t kDrmFormatArgb8888 = 0x34325241u;

// Poll timeout / keep-alive self-tick interval (ms) for the animated loop when
// the compositor withholds frame callbacks (occluded surface). ~30 Hz fallback.
constexpr int kTickMs = 33;

// How long a frame callback of the toplevel may take before its plane is asked
// for one (follow_plane).
constexpr std::uint64_t kOverdueNs = 200'000'000ull;

// Event-less globals use WlPtr::Attach; interfaces with events use handler
// subclasses.
class CompositorH : public CWlCompositor<CompositorH> {};
// wl_shm — not used for buffers on the dma-buf path, only to load the cursor
// theme (wl_cursor_theme_load needs a wl_shm). Formats are ignored.
class ShmH : public CWlShm<ShmH> {
 public:
  void OnFormat(std::uint32_t) override {}
};
class SurfaceH : public CWlSurface<SurfaceH> {};
// The wl_buffer's release event clears the busy flag (compositor done reading
// the frame).
class BufferH : public CWlBuffer<BufferH> {
 public:
  bool* busy = nullptr;
  // What keeps the buffer's memory from its producer, let go with the buffer:
  // a producer may be waiting for it, and draw no frame until it comes.
  std::shared_ptr<void>* hold = nullptr;
  void OnRelease() override {
    if (busy != nullptr)
      *busy = false;
    if (hold != nullptr)
      hold->reset();
  }
};
// wl_surface.frame: the compositor's "ready for the next frame" tick (vsync).
class FrameH : public CWlCallback<FrameH> {
 public:
  bool* need = nullptr;
  std::uint64_t* count = nullptr;
  const bool* deaf = nullptr;  // for a test: while set, the event is dropped
  void OnDone(std::uint32_t) override {
    if (deaf != nullptr && *deaf)
      return;
    if (need != nullptr)
      *need = true;
    if (count != nullptr)
      ++*count;
  }
};
// zwp_linux_buffer_params_v1 carries created/failed events; create_immed
// doesn't use them, so a bare handler suffices.
class BufferParamsH : public dmabuf::CZwpLinuxBufferParamsV1<BufferParamsH> {};

// wl_subcompositor / wl_subsurface: no events; bare handlers suffice.
class SubcompositorH : public CWlSubcompositor<SubcompositorH> {};
class SubsurfaceH : public CWlSubsurface<SubsurfaceH> {};
class ViewporterH : public vp::CWpViewporter<ViewporterH> {
};  // event-less -> Attach
class ViewportH : public vp::CWpViewport<ViewportH> {};
// wp_fractional_scale_v1: the scale the compositor wants this surface drawn
// at, in 120ths. It says so when the surface is made and again whenever the
// answer changes: the window was moved to an output of another scale, or the
// output's scale was changed.
class FracScaleMgrH : public fs::CWpFractionalScaleManagerV1<FracScaleMgrH> {};
class FracScaleH : public fs::CWpFractionalScaleV1<FracScaleH> {
 public:
  int* preferred_120 = nullptr;  // -> the presenter's preferred_120_
  void OnPreferredScale(uint32_t scale) override {
    if (preferred_120 != nullptr)
      *preferred_120 = static_cast<int>(scale);
  }
};
class RegionH : public CWlRegion<RegionH> {
};  // wl_region for the toplevel opaque region (video hole)
// wp_color_representation_manager_v1: the compositor lists the matrix and
// range pairs it converts YUV with. Only a listed pair may be set; another
// is a protocol error, which ends the connection.
class ColorManagerH
    : public cr::CWpColorRepresentationManagerV1<ColorManagerH> {
 public:
  void OnSupportedAlphaMode(std::uint32_t) override {}
  void OnSupportedCoefficientsAndRanges(std::uint32_t coefficients,
                                        std::uint32_t range) override {
    if (pairs_.size() < 64)  // the protocol has 8 x 2
      pairs_.push_back((coefficients << 8) | (range & 0xffu));
  }
  void OnDone() override {}
  bool supports(std::uint32_t coefficients, std::uint32_t range) const {
    return std::find(pairs_.begin(), pairs_.end(),
                     (coefficients << 8) | (range & 0xffu)) != pairs_.end();
  }

 private:
  std::vector<std::uint32_t> pairs_;
};
class ColorSurfaceH
    : public cr::CWpColorRepresentationSurfaceV1<ColorSurfaceH> {
};  // event-less -> Attach

// ── SubsurfacePlane: a video HW-plane path
// ───────────────────────────────────────────────────── A wl_subsurface under
// the app's main wl_surface, onto which a decoded video frame is presented
// DIRECTLY as a Linux dma-buf (zwp_linux_dmabuf_v1) — the compositor scans it
// out on a DRM overlay plane (or GPU-composites), doing YUV→RGB + scaling.
// Zero-copy, zero-CPU, no Skia/YCbCr in acl: this is the "video → hardware
// plane, decoder writes direct" path. First concrete piece — the Wayland
// plumbing; routing (MediaCodec → here) and precise on-screen geometry iterate
// from this.
class SubsurfacePlane {
 public:
  // Create the child surface + subsurface under `parent`. `create_params`
  // yields a fresh zwp_linux_buffer_params_v1 proxy (the presenter binds it to
  // feedback_.CreateParams()) — passed as a functor so this stays decoupled
  // from the DmabufFeedback<Presenter> type (defined later).
  bool create(CompositorH& comp,
              SubcompositorH& subcomp,
              SurfaceH& parent,
              ViewporterH* viewporter,
              ColorManagerH* color_manager,
              std::function<wl_proxy*()> create_params,
              std::string* err) noexcept {
    create_params_ = std::move(create_params);
    color_manager_ = color_manager;
    if (!wl::SetupHandler(
            surface_,
            wl::construct<wl_surface_traits,
                          wl_compositor_traits::Op::CreateSurface>(comp))) {
      if (err)
        *err = "child wl_surface create failed";
      return false;
    }
    // wl_subsurface has no events -> Attach (SetupHandler would require an
    // event dispatcher).
    wl_proxy* ss = wl::construct<wl_subsurface_traits,
                                 wl_subcompositor_traits::Op::GetSubsurface>(
        subcomp, surface_.Get()->GetProxy(), parent.GetProxy());
    if (ss == nullptr) {
      if (err)
        *err = "wl_subcompositor.get_subsurface failed";
      return false;
    }
    subsurface_.Attach(ss);
    // Desync: the video plane commits its own frames at the decode cadence,
    // independent of the app's UI commits (a synced subsurface would only
    // update when the parent commits).
    subsurface_.Get()->SetDesync();
    // Stack the video plane BELOW the parent (the app UI surface). The app lays
    // the video out as a full-screen BACKGROUND (SurfaceView fillMaxSize) with
    // its UI composited on top; the UI surface is made ARGB and the
    // SurfaceView's rect is punched transparent (see the RenderNode-walk
    // hole-punch), so the video shows through the hole while the UI draws over
    // the rest. Above the parent (the old default) the opaque video occluded
    // the whole UI.
    parent_ = parent.GetProxy();
    subsurface_.Get()->PlaceBelow(parent_);
    // The plane takes no input, wherever it is stacked: over the app's surface
    // (stack) it would take the pointer and the touches meant for the views.
    // An empty region; it is copied when set.
    if (wl_proxy* rraw =
            wl::construct<wl_region_traits,
                          wl_compositor_traits::Op::CreateRegion>(comp)) {
      wl::WlPtr<RegionH> none;
      none.Attach(rraw);
      surface_.Get()->SetInputRegion(none.Get()->GetProxy());
    }
    // wp_viewport on the child surface: scale the decoded buffer (its own
    // encoded size) to the video View's on-screen rect. Without it the
    // compositor shows the buffer at 1:1 buffer pixels, so a 1280x720 clip
    // lands as a fixed block in a corner instead of filling the view.
    if (viewporter != nullptr) {
      if (wl_proxy* vraw =
              wl::construct<vp::wp_viewport_traits,
                            vp::wp_viewporter_traits::Op::GetViewport>(
                  *viewporter, surface_.Get()->GetProxy()))
        viewport_.Attach(vraw);
    }
    created_ = true;
    return true;
  }

  // Fit the decoded buffer (src_w x src_h) into the video View (dst_w x dst_h)
  // with RESIZE_MODE_ZOOM: scale to FILL the view while preserving the source
  // aspect, cropping the overflow (wp_viewport set_source = the centered
  // visible source rect, set_destination = the view). Applied on the child
  // surface's own commit (present()). Without the source crop the buffer is
  // stretched to the view, distorting a 16:9 video in a portrait window. Set
  // the plane's wp_viewport SOURCE crop (buffer sub-rect, in buffer pixels) and
  // DESTINATION size (on-screen size). The caller derives these from the app's
  // SurfaceView bounds intersected with the window (clamp + crop), so the app's
  // resize mode (ZOOM/FIT/FILL — it sizes the SurfaceView) is honored and any
  // overflow past the window edge is cropped rather than spilling onto the
  // desktop.
  void set_source_dest(double sx,
                       double sy,
                       double sw,
                       double sh,
                       int dst_w,
                       int dst_h) noexcept {
    if (viewport_.Get() == nullptr || sw <= 0 || sh <= 0 || dst_w <= 0 ||
        dst_h <= 0)
      return;
    if (sx == geo_sx_ && sy == geo_sy_ && sw == geo_sw_ && sh == geo_sh_ &&
        dst_w == dest_w_ && dst_h == dest_h_)
      return;
    viewport_.Get()->SetSource(
        wl_fixed_from_double(sx), wl_fixed_from_double(sy),
        wl_fixed_from_double(sw), wl_fixed_from_double(sh));
    viewport_.Get()->SetDestination(dst_w, dst_h);
    geo_sx_ = sx;
    geo_sy_ = sy;
    geo_sw_ = sw;
    geo_sh_ = sh;
    dest_w_ = dst_w;
    dest_h_ = dst_h;
  }

  bool created() const noexcept { return created_; }

  // Stack the plane over the parent surface, or under it. Double-buffered on
  // the PARENT, as the position is: the caller commits the parent.
  void stack(bool on_top) noexcept {
    if (subsurface_.Get() == nullptr || parent_ == nullptr)
      return;
    if (on_top)
      subsurface_.Get()->PlaceAbove(parent_);
    else
      subsurface_.Get()->PlaceBelow(parent_);
  }

  // Position of the plane's top-left in the PARENT surface's coordinate space.
  // Double-buffered on the PARENT: the caller must commit the parent surface
  // for a position change to take effect.
  void set_position(int x, int y) noexcept {
    if (subsurface_.Get() != nullptr && (x != x_ || y != y_)) {
      subsurface_.Get()->SetPosition(x, y);
      x_ = x;
      y_ = y;
      pos_dirty_ = true;
    }
  }
  bool take_pos_dirty() noexcept {
    bool d = pos_dirty_;
    pos_dirty_ = false;
    return d;
  }

  // Present one decoded frame (a distinct dma-buf each time — queue_imported
  // semantics) directly on the plane: import fd → wl_buffer → attach + damage +
  // commit (desync ⇒ takes effect now). Buffers stay alive until
  // wl_buffer.release; released ones are pruned so memory is bounded. MUST run
  // on the Wayland thread (the presenter marshals frames from the decode
  // thread). False if the frame was dropped.
  bool present(const gfx::DmabufFrame& frame) noexcept {
    if (!created_ || surface_.Get() == nullptr || frame.fd < 0)
      return false;
    // No wl_surface.frame throttle here: the decode side already paces to the
    // source timeline (input pacing) and the wake eventfd drives commits, so
    // gating on the plane's own frame callback would just drop frames whenever
    // the compositor's callback lags (it was dropping ~1300/1500 -> ~4fps). The
    // inflight cap below is the real backpressure (compositor not releasing
    // buffers). Prune buffers the compositor has released.
    inflight_.erase(std::remove_if(inflight_.begin(), inflight_.end(),
                                   [](const std::unique_ptr<InFlight>& b) {
                                     return !b->busy;
                                   }),
                    inflight_.end());
    if (inflight_.size() >= kMaxInFlight) {
      if (diag_ && (++bail_full_ % 120 == 1))
        log::i(
            "acl.wm.dmabuf",
            "video plane: inflight FULL x{} (compositor not releasing buffers)",
            bail_full_);
      return false;  // compositor lagging — drop this frame
    }
    wl_proxy* praw = create_params_();
    if (praw == nullptr)
      return false;
    wl::WlPtr<BufferParamsH> params;
    params.Attach(praw);
    for (std::uint32_t i = 0; i < frame.plane_count; ++i) {
      params.Get()->Add(
          frame.plane_fd(i), i, frame.planes[i].offset, frame.planes[i].stride,
          static_cast<std::uint32_t>(frame.modifier >> 32u),
          static_cast<std::uint32_t>(frame.modifier & 0xffffffffu));
    }
    wl_proxy* braw = wl::construct<
        wl_buffer_traits,
        dmabuf::zwp_linux_buffer_params_v1_traits::Op::CreateImmed>(
        *params.Get(), static_cast<std::int32_t>(frame.buffer_width()),
        static_cast<std::int32_t>(frame.buffer_height()), frame.drm_format, 0u);
    if (braw == nullptr)
      return false;
    auto slot = std::make_unique<InFlight>();
    if (!wl::SetupHandler(slot->buf, braw))
      return false;  // wires wl_buffer.release -> busy=false
    slot->buf.Get()->busy = &slot->busy;
    slot->busy = true;
    slot->hold = frame.hold;
    slot->buf.Get()->hold = &slot->hold;
    // Arm the next-frame tick before commit — its OnDone re-sets frame_ready_,
    // which (via the readable wl fd) wakes the looper to drain + present the
    // next decoded frame.
    if (wl_proxy* raw =
            wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                *surface_.Get())) {
      frame_cb_._SetProxy(raw);
      frame_cb_.need = &frame_ready_;
      frame_cb_.count = &callbacks_;
    }
    frame_ready_ = false;
    say_color(frame);
    surface_.Get()->Attach(slot->buf.Get()->GetProxy(), 0, 0);
    surface_.Get()->DamageBuffer(
        0, 0, static_cast<std::int32_t>(frame.buffer_width()),
        static_cast<std::int32_t>(frame.buffer_height()));
    surface_.Get()->Commit();
    shown_ = true;
    inflight_.push_back(std::move(slot));
    if (diag_ && (++presented_ % 30 == 1))
      log::i("acl.wm.dmabuf",
             "video plane: presented {} frames (inflight={}, cb_ready arms)",
             presented_, inflight_.size());
    return true;
  }
  void set_diag(bool d) noexcept { diag_ = d; }

  // Detach (hide): attach a null buffer + commit. The plane occupies no pixels
  // until the next present.
  void hide() noexcept {
    if (surface_.Get() == nullptr)
      return;
    surface_.Get()->Attach(nullptr, 0, 0);
    surface_.Get()->Commit();
    shown_ = false;
  }
  // The frame callbacks the plane has had.
  std::uint64_t callbacks() const noexcept { return callbacks_; }
  // Asks for a frame callback with a commit that has no new buffer. It comes
  // only while the compositor shows the plane.
  void ask_callback() noexcept {
    if (surface_.Get() == nullptr || !shown_)
      return;
    if (wl_proxy* raw =
            wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                *surface_.Get())) {
      frame_cb_._SetProxy(raw);
      frame_cb_.need = &frame_ready_;
      frame_cb_.count = &callbacks_;
    }
    surface_.Get()->Damage(0, 0, 1, 1);
    surface_.Get()->Commit();
  }
  // A frame is on the plane.
  bool shown() const noexcept { return shown_; }
  // Apply a changed viewport to the frame already on the plane: a commit with
  // no new buffer.
  void commit_geometry() noexcept {
    if (surface_.Get() != nullptr && shown_)
      surface_.Get()->Commit();
  }

 private:
  static constexpr std::size_t kMaxInFlight = 4;
  struct InFlight {
    wl::WlPtr<BufferH> buf;
    bool busy = false;
    // The frame's hold on its decoder surface, kept until the compositor
    // releases the buffer.
    std::shared_ptr<void> hold;
  };
  wl::WlPtr<SurfaceH> surface_;
  wl::WlPtr<SubsurfaceH> subsurface_;
  wl_proxy* parent_ = nullptr;  // the surface the plane is stacked against
  wl::WlPtr<ViewportH>
      viewport_;  // scales the buffer to the View bounds (may be null)
  int dest_w_ = 0, dest_h_ = 0;
  double geo_sx_ = -1, geo_sy_ = -1, geo_sw_ = -1,
         geo_sh_ = -1;  // last viewport source (dedup)
  FrameH
      frame_cb_;  // wl_surface.frame for the plane; OnDone re-sets frame_ready_
  bool frame_ready_ =
      true;  // may present now (true) / waiting for the compositor's frame tick
  bool diag_ = false;
  std::uint64_t callbacks_ = 0;
  std::uint64_t presented_ = 0, bail_full_ = 0;
  std::vector<std::unique_ptr<InFlight>> inflight_;
  // Tells the compositor what `frame`'s YUV is converted with, where it can
  // be told (wp_color_representation). Left to itself a compositor picks a
  // matrix by its own rule: for one 640x360 frame Weston 15 took BT.709 and
  // sway BT.601, and green differed by 25 of 255. Takes effect with the
  // commit that follows. An RGB frame (one the converter made) has no matrix:
  // the object is destroyed, which unsets what was said.
  void say_color(const gfx::DmabufFrame& frame) noexcept {
    // A WlPtr's Get() is never null; whether it holds an object is IsNull().
    if (color_manager_ == nullptr || color_manager_->IsNull())
      return;
    constexpr std::uint32_t kNv12 = 0x3231564e, kP010 = 0x30313050,
                            kP030 = 0x30333050;
    std::uint32_t coefficients = 0;  // 0: nothing to say
    std::uint32_t range = 0;
    if (frame.drm_format == kNv12 || frame.drm_format == kP010 ||
        frame.drm_format == kP030) {
      const gfx::VideoColor c = gfx::video_color(frame);
      using K = cr::WpColorRepresentationSurfaceV1Coefficients;
      using R = cr::WpColorRepresentationSurfaceV1Range;
      coefficients = static_cast<std::uint32_t>(
          c.matrix == gfx::YuvMatrix::Bt709    ? K::Bt709
          : c.matrix == gfx::YuvMatrix::Bt2020 ? K::Bt2020
                                               : K::Bt601);
      range = static_cast<std::uint32_t>(c.full_range ? R::Full : R::Limited);
      if (!color_manager_->supports(coefficients, range))
        coefficients = 0;
    }
    if (coefficients == 0) {
      if (!color_.IsNull()) {
        color_.Reset();
        color_said_ = 0;
      }
      return;
    }
    if (color_.IsNull()) {
      wl_proxy* raw = wl::construct<
          cr::wp_color_representation_surface_v1_traits,
          cr::wp_color_representation_manager_v1_traits::Op::GetSurface>(
          *color_manager_, surface_.Get()->GetProxy());
      if (raw == nullptr)
        return;
      color_.Attach(raw);
    }
    const std::uint32_t said = (coefficients << 8) | range;
    if (said == color_said_)
      return;
    color_.Get()->SetCoefficientsAndRange(coefficients, range);
    color_said_ = said;
    log::i("acl.wm.dmabuf", "video plane: the compositor is told {} {} range",
           coefficients == 2   ? "BT.709"
           : coefficients == 6 ? "BT.2020"
                               : "BT.601",
           range == 1 ? "full" : "limited");
  }

  ColorManagerH* color_manager_ = nullptr;  // the presenter's; may be null
  wl::WlPtr<ColorSurfaceH> color_;          // while a matrix is said
  std::uint32_t color_said_ = 0;            // coefficients << 8 | range
  std::function<wl_proxy*()> create_params_;
  int x_ = 0, y_ = 0;
  bool created_ = false;
  bool pos_dirty_ = false;
  bool shown_ = false;  // a buffer is attached
};

// xdg_toplevel handler. xdg_toplevel.configure carries a `states` array; the
// wcs XdgToplevelHandler decodes the v1/v2 states but deliberately omits
// `suspended` (xdg-shell v6) — which is exactly the "surface is not ordinarily
// visible, avoid rendering" signal acl wants to pause the present loop when the
// toplevel is occluded (screen locked, minimized, workspace switched). A
// compositor withholds wl_surface.frame ticks while occluded, so the loop
// already gates; `suspended` makes it explicit (skip rendering invisible frames
// even on compositors that keep ticking) and lets us re-arm promptly on resume.
// So drive the toplevel off the generated CXdgToplevel and parse `suspended`
// here, updating the presenter's flags by pointer (no Presenter dependency —
// defined before it).
constexpr std::uint32_t kXdgToplevelStateSuspended =
    9;  // xdg_toplevel.state.suspended (xdg-shell v6)
constexpr std::uint32_t kXdgToplevelStateMaximized = 1;
constexpr std::uint32_t kXdgToplevelStateFullscreen = 2;
class ToplevelH : public CXdgToplevel<ToplevelH> {
 public:
  bool* suspended =
      nullptr;  // -> presenter's suspended_ (gates ready()/present)
  bool* need_frame =
      nullptr;             // -> presenter's need_frame_ (re-armed on resume)
  bool* closed = nullptr;  // -> presenter's closed_
  // -> the presenter's record of the size last asked for. The surface keeps
  // its own size unless the caller takes this up (IPresenter::take_resize).
  std::int32_t* asked_w = nullptr;
  std::int32_t* asked_h = nullptr;
  // -> the presenter's record of the room the compositor last said the
  // window has (configure_bounds: on a desktop, its work area).
  std::int32_t* bounds_w = nullptr;
  std::int32_t* bounds_h = nullptr;
  // -> whether the window fills what it was given: maximized or fullscreen.
  bool* fills = nullptr;
  void OnConfigure(std::int32_t w, std::int32_t h, wl_array* states) override {
    if (w > 0 && h > 0 && asked_w != nullptr && asked_h != nullptr) {
      *asked_w = w;
      *asked_h = h;
    }
    bool sus = false;
    bool full = false;
    if (states != nullptr && states->data != nullptr) {
      const auto* v = static_cast<const std::uint32_t*>(states->data);
      for (std::size_t i = 0, n = states->size / sizeof(std::uint32_t); i < n;
           ++i) {
        if (v[i] == kXdgToplevelStateSuspended)
          sus = true;
        else if (v[i] == kXdgToplevelStateMaximized ||
                 v[i] == kXdgToplevelStateFullscreen)
          full = true;
      }
    }
    if (fills != nullptr)
      *fills = full;
    const bool was = (suspended != nullptr && *suspended);
    if (was != sus)
      log::i(kTag, "xdg_toplevel {}",
             sus ? "suspended (occluded) — pausing present"
                 : "resumed — re-arming present");
    if (suspended != nullptr)
      *suspended = sus;
    if (was && !sus && need_frame != nullptr)
      *need_frame = true;  // resume -> produce next frame
  }
  void OnClose() override {
    if (closed != nullptr)
      *closed = true;
  }
  void OnConfigureBounds(std::int32_t w, std::int32_t h) override {
    if (bounds_w != nullptr && bounds_h != nullptr) {
      *bounds_w = w;
      *bounds_h = h;
    }
  }
  void OnWmCapabilities(wl_array*) override {}
};

namespace agl = agl_shell::client;
namespace ivi = ivi_application::client;
namespace fsh = fullscreen_shell_unstable_v1::client;

// ── Wayland shell selection (ACL_WL_SHELL)
// ─────────────────────────────────────────── The compositor role the surface
// takes. `Xdg` (default) is the desktop stable shell; `Agl` targets AGL's
// agl_shell (a4l acts as the shell client — background/panel, the
// ivi-homescreen automotive pattern); `Ivi` targets ivi-shell's ivi_application
// (numeric surface id); `Simple` uses zwp_fullscreen_shell_v1 (present a
// surface, no wm).
enum class ShellKind { Xdg, Agl, Ivi, Simple };
// The agl_shell surface role (ACL_AGL_WINDOW_TYPE); Background is the default
// homescreen role.
enum class AglRole {
  Background,
  PanelTop,
  PanelBottom,
  PanelLeft,
  PanelRight,
  Normal
};

ShellKind shell_from_env() noexcept {
  const char* s = std::getenv("ACL_WL_SHELL");
  if (s == nullptr || *s == '\0')
    return ShellKind::Xdg;  // default: xdg (desktop)
  const std::string_view v(s);
  if (v == "agl")
    return ShellKind::Agl;
  if (v == "ivi")
    return ShellKind::Ivi;
  if (v == "simple" || v == "fullscreen")
    return ShellKind::Simple;
  return ShellKind::Xdg;  // "xdg" or anything unrecognized
}
AglRole agl_role_from_env() noexcept {
  const char* s = std::getenv("ACL_AGL_WINDOW_TYPE");
  if (s == nullptr || *s == '\0')
    return AglRole::Background;
  const std::string_view v(s);
  if (v == "panel-top")
    return AglRole::PanelTop;
  if (v == "panel-bottom")
    return AglRole::PanelBottom;
  if (v == "panel-left")
    return AglRole::PanelLeft;
  if (v == "panel-right")
    return AglRole::PanelRight;
  if (v == "normal")
    return AglRole::Normal;
  return AglRole::Background;
}
// agl_shell: bound_ok/bound_fail report whether the compositor granted us the
// shell role (only one client may hold it); app_state/app_on_output drive app
// activation (unused — a4l presents its own surface, it is not the app
// launcher).
class AglShellH : public agl::CAglShell<AglShellH> {
 public:
  bool bound_ok = false;
  bool bound_done = false;
  void OnBoundOk() override {
    bound_ok = true;
    bound_done = true;
  }
  void OnBoundFail() override {
    bound_ok = false;
    bound_done = true;
  }
  void OnAppState(const char*, std::uint32_t) override {}
  void OnAppOnOutput(const char*, const char*) override {}
};
// ivi_application has no events; a bare proxy is enough to call surface_create.
class IviAppH : public ivi::CIviApplication<IviAppH> {};
// ivi_surface.configure(width,height): the compositor's size for this ivi id.
// Sets the presenter's configured_ flag (pointed at like FrameH::need) so the
// first frame can go.
class IviSurfaceH : public ivi::CIviSurface<IviSurfaceH> {
 public:
  bool* configured = nullptr;
  bool* need = nullptr;
  // -> the presenter's record of the size last asked for, as ToplevelH. An
  // ivi_surface has no states and no close; a size is all it is told.
  std::int32_t* asked_w = nullptr;
  std::int32_t* asked_h = nullptr;
  void OnConfigure(std::int32_t width, std::int32_t height) override {
    if (width > 0 && height > 0 && asked_w != nullptr && asked_h != nullptr) {
      *asked_w = width;
      *asked_h = height;
    }
    if (configured != nullptr)
      *configured = true;
    if (need != nullptr)
      *need = true;
  }
};
// zwp_fullscreen_shell_v1: capability advertises the supported present methods
// (unused).
class FullscreenShellH : public fsh::CZwpFullscreenShellV1<FullscreenShellH> {
 public:
  void OnCapability(std::uint32_t) override {}
};

class Presenter;

// wl_seat: on the capabilities event, create the wl_pointer / wl_keyboard and
// point their handlers at the Presenter (which delivers the app-facing
// MotionEvent/KeyEvent). Mirrors the shm presenter's SeatH. Forward-declared
// Presenter is enough (used by pointer only).
class SeatH : public CWlSeat<SeatH> {
 public:
  Presenter* app_ = nullptr;
  wl::WlPtr<wl::PointerHandler<Presenter>>* pointer_slot_ = nullptr;
  wl::WlPtr<wl::KeyboardHandler<Presenter>>* keyboard_slot_ = nullptr;
  wl::WlPtr<wl::TouchHandler<Presenter>>* touch_slot_ = nullptr;
  void OnCapabilities(std::uint32_t caps) override {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) != 0u && pointer_slot_ != nullptr &&
        pointer_slot_->IsNull()) {
      if (wl::SetupHandler(
              *pointer_slot_,
              wl::construct<wl_pointer_traits, wl_seat_traits::Op::GetPointer>(
                  *this)))
        pointer_slot_->Get()->app_ = app_;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0u &&
        keyboard_slot_ != nullptr && keyboard_slot_->IsNull()) {
      if (wl::SetupHandler(
              *keyboard_slot_,
              wl::construct<wl_keyboard_traits,
                            wl_seat_traits::Op::GetKeyboard>(*this)))
        keyboard_slot_->Get()->app_ = app_;
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) != 0u && touch_slot_ != nullptr &&
        touch_slot_->IsNull()) {
      if (wl::SetupHandler(
              *touch_slot_,
              wl::construct<wl_touch_traits, wl_seat_traits::Op::GetTouch>(
                  *this)))
        touch_slot_->Get()->app_ = app_;
    }
  }
};

// wl_data_device_manager / wl_data_device — clipboard endpoint. a4l only sets
// the SELECTION (copy); paste/drag-and-drop events are ignored (not needed for
// Share / setPrimaryClip).
class DataDevMgrH : public CWlDataDeviceManager<DataDevMgrH> {};
class DataDeviceH : public CWlDataDevice<DataDeviceH> {};
// wl_data_source — serves the clipboard text. The compositor sends OnSend(mime,
// fd) when another client pastes; write the UTF-8 text to the fd and close it.
// `text` lives with the handler (stable across the WlPtr) so it survives until
// the selection is replaced or canceled.
class DataSourceH : public CWlDataSource<DataSourceH> {
 public:
  std::string text;
  void OnSend(const char* /*mime*/, std::int32_t fd) override {
    if (fd < 0)
      return;
    const char* p = text.data();
    std::size_t left = text.size();
    while (left > 0) {
      const ssize_t n = ::write(fd, p, left);
      if (n < 0) {
        if (errno == EINTR)
          continue;
        break;
      }
      if (n == 0)
        break;
      p += n;
      left -= static_cast<std::size_t>(n);
    }
    ::close(fd);
  }
};

// The presenter is the DmabufFeedback "App": it receives OnDmabufFeedback (v4
// tranches) and OnDmabufLegacyFormat (v1–v3 fallback) via the wcs binding, and
// drives xdg-shell. It is also the pointer/keyboard/IME listener (input parity
// with the shm presenter).
class Presenter : public IPresenter, public wl::ime::TextInputListener {
 public:
  ~Presenter() override {
    if (second_reader_.joinable()) {
      second_reader_stop_ = true;
      second_reader_.join();
    }
    ping_.stop();
    presentation_.Release();
    ti_.Release();
  }  // idempotent; static path too

  // Static present: render once, re-attach the same frame each tick.
  bool run(const DmabufRenderFn& render,
           std::string_view title,
           std::string_view app_id,
           int frames) noexcept {
    max_frames_ = frames < 0 ? 0 : static_cast<std::uint64_t>(frames);
    if (!setup(title, app_id))
      return false;
    // Ask the producer for a frame targeting one of the advertised modifiers.
    gfx::DmabufFrame frame;
    if (!render(mods_, &frame) || frame.fd < 0) {
      log::w(kTag, "dmabuf present: producer did not yield a frame");
      return false;
    }
    log::i(kTag, "dmabuf present: {}x{} {} modifier=0x{:x} {} plane(s)",
           frame.width, frame.height, frame.modifier_tiled ? "tiled" : "linear",
           frame.modifier, frame.plane_count);
    if (!build_buffer(frame))
      return false;
    return present_loop();
  }

  // Animated present (S4b): render a fresh GPU frame each vsync tick into a
  // free ping-pong buffer. `input`/`want_ime` are accepted for API parity;
  // wl_seat/text-input binding is a follow-up (the shm path carries input
  // today), so they are unused here for now.
  bool run_loop(const DmabufFrameFn& render,
                const InputCallback& input,
                bool want_ime,
                std::string_view title,
                std::string_view app_id,
                std::uint64_t max_frames) noexcept {
    max_frames_ = max_frames;
    input_ = &input;
    want_ime_ = want_ime;
    if (!setup(title, app_id))
      return false;
    frame_fn_ = &render;
    // Enable text input on the surface once it's configured (mirrors the shm
    // path).
    if (ime_bound_) {
      ti_.SetContentType(wl::ime::ContentHint::kNone,
                         wl::ime::ContentPurpose::kNormal);
      ti_.Activate();
    }
    return present_loop_dynamic();
  }

  // ── IPresenter (approach A): the Android Looper drives; we expose primitives
  // ────────── Connect + create the titled toplevel, leaving the presenter
  // ready for its first frame. Owns `input` (the heap presenter outlives the
  // caller, unlike run_loop's borrowed ref).
  bool open(int width,
            int height,
            std::string_view title,
            std::string_view app_id,
            InputCallback input,
            bool want_ime) noexcept {
    w_ = width;
    h_ = height;
    owned_input_ = std::move(input);
    input_ = &owned_input_;
    want_ime_ = want_ime;
    max_frames_ = 0;
    if (!setup(title, app_id))
      return false;
    // Text-input starts INACTIVE: the compositor keyboard is shown only when
    // the app focuses a text field (InputMethodManager.showSoftInput →
    // set_ime_visible(true)), not always-on. ime_bound_ stays set so
    // set_ime_visible can Activate/Deactivate the bound text_input on demand.
    // ACL_IME_FORCE_SHOW: diagnostic — force text-input active at open, to
    // isolate the Wayland side (does the compositor show an OSK on
    // text-input-v3 enable?) from the Android IMM focus gate.
    if (const char* f = std::getenv("ACL_IME_FORCE_SHOW");
        f != nullptr && *f != '\0')
      set_ime_visible(true);
    // From here the app's main thread reads the connection, when it is free to.
    if (!xdg_wm_base_.IsNull() && !xdg_surface_.IsNull())
      ping_.start(display_.Get(), xdg_wm_base_.Get()->GetProxy(), [this] {
        const std::uint64_t one = 1;
        [[maybe_unused]] const auto n =
            ::write(video_wake_fd_, &one, sizeof(one));
      });
    return true;
  }

  // IME show/hide from the app's InputMethodManager (approach A: called on the
  // present/looper thread, same thread as the wl dispatch — no cross-thread
  // wl_proxy access). Activate() enables the text_input + commits (content
  // type/surrounding text staged); Deactivate() disables it.
  void set_ime_visible(bool visible) noexcept override {
    if (!visible && ime_hide_held_ &&
        std::chrono::steady_clock::now() - ime_held_at_ >= kImeHoldLimit)
      send_ime_hide();  // asked for again: the size never came
    if (!ime_bound_ || ime_visible_ == visible)
      return;
    ime_visible_ = visible;
    if (visible) {
      // The window's height without the keyboard, as far as it is known: one
      // that is shown again may still have the window small.
      ime_full_h_ =
          std::max(asked_h(), asked_w_ == ime_full_w_ ? ime_full_h_ : 0);
      ime_full_w_ = asked_w_;
    }
    if (visible && std::exchange(ime_hide_held_, false)) {
      // Hidden and shown again before the hide was sent: it is still up, and
      // what it is for may be another field.
      if (ime_entered_)
        push_ime_state();
    } else if (visible) {
      // zwp_text_input_v3: enable → (state) → commit. The facade's Activate()
      // only actually enables once the compositor has sent `enter` (surface
      // focused); before that it just records intent (want_active_) and OnEnter
      // issues the enable. set_content_type/set_surrounding_text are only legal
      // on an ENABLED text_input, so only push state here when already entered
      // — otherwise OnEnter pushes it. (Pushing before enable is a protocol
      // violation the compositor rejects, which is why mutter never showed the
      // OSK.) Version 2 has a request for the on-screen keyboard as well, and
      // KWin (6.7) keeps it hidden without one.
      ti_.Activate();
      if (ime_entered_) {
        ti_.ShowPanel();
        push_ime_state();
      }
    } else if (size_due() || events_waiting()) {
      // KWin (5.27) makes the window smaller for its keyboard, and larger
      // again when the text input is disabled, if it is smaller by then. An
      // app that shows and hides the keyboard while its main thread is busy
      // had it disabled first and drew the smaller size after, and kept it.
      // So the hide waits for the size asked for (settle_ime).
      ime_hide_held_ = true;
      ime_held_at_ = std::chrono::steady_clock::now();
      const std::uint64_t one = 1;
      [[maybe_unused]] const auto n =
          ::write(video_wake_fd_, &one, sizeof(one));
      log::i("acl.wm.dmabuf", "IME hide, after the window's size");
      return;
    } else {
      ti_.Deactivate();  // facade issues disable + commit
    }
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    log::i("acl.wm.dmabuf", "IME {} (text-input-v3)",
           visible ? "show" : "hide");
  }
  // See IPresenter. KWin (6.8) did nothing about the first request after it
  // started. What brought its keyboard was the text input disabled and enabled
  // again. That takes down a keyboard that is up, so it is done only where the
  // window did not get smaller, as it does for a phone's keyboard, and once.
  void ask_ime_again(bool no_answer) noexcept override {
    if (!ime_bound_ || !ime_visible_ || !ime_entered_ || ime_hide_held_)
      return;
    if (no_answer) {
      // Version 1 has no request for the keyboard that could be missed.
      if (ti_ver_ < 2 || asked_w_ != ime_full_w_ || asked_h() < ime_full_h_)
        return;
      ti_.Deactivate();
      ti_.Activate();
    }
    ti_.ShowPanel();
    push_ime_state();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    log::i("acl.wm.dmabuf", "IME show again ({})",
           no_answer ? "the window kept its size" : "asked for");
  }
  // The window's height in surface units, by the compositor's last word.
  std::int32_t asked_h() const noexcept {
    return asked_h_ > 0 ? asked_h_ : surface_h();
  }
  // What the field with the keyboard takes: an Android EditorInfo.inputType.
  void set_ime_type(std::uint32_t input_type) noexcept override {
    if (ime_type_ == input_type)
      return;
    ime_type_ = input_type;
    if (!ime_bound_ || !ime_visible_ || !ime_entered_)
      return;  // said when it is shown
    push_ime_state();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
  }
  // Whether the compositor asked for a size the window has not been drawn at.
  // Only while the caller takes sizes up, and frames are being shown.
  bool size_due() const noexcept {
    if (!sizes_taken_ || !configured_ || suspended_ || hidden_ || closed_ ||
        asked_w_ <= 0 || asked_h_ <= 0)
      return false;
    return asked_w_ != taken_w_ || asked_h_ != taken_h_ ||
           frames_since_size_.load(std::memory_order_relaxed) < kFramesToFit;
  }
  // Whether the connection holds events a4l has not acted on yet.
  bool events_waiting() noexcept {
    wl_display* const d = display_.Get();
    if (wl_display_prepare_read(d) != 0)
      return true;
    wl_display_cancel_read(d);
    pollfd pfd{wl_display_get_fd(d), POLLIN, 0};
    return ::poll(&pfd, 1, 0) > 0;
  }
  // The hide set_ime_visible held, once the window has its size. After events
  // were read; a frame's callback brings the next look.
  void settle_ime() noexcept {
    if (ime_hide_held_ && !size_due())
      send_ime_hide();
  }
  void send_ime_hide() noexcept {
    ime_hide_held_ = false;
    ti_.Deactivate();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    log::i("acl.wm.dmabuf", "IME hide (text-input-v3)");
  }
  // A frame was handed over. One drawn before the last size was taken can
  // come after it, so a frame counts by its size. Where that is not known
  // (width 0), or never is the one asked for, some frames do.
  void count_frame(std::uint32_t width, std::uint32_t height) noexcept {
    const auto w = static_cast<std::uint32_t>(fit_w_);
    const auto h = static_cast<std::uint32_t>(fit_h_);
    if (width != 0 && width == w && height == h)
      frames_since_size_.store(kFramesToFit, std::memory_order_relaxed);
    else
      frames_since_size_.fetch_add(1, std::memory_order_relaxed);
  }
  // Put UTF-8 text on the compositor clipboard (wl_data_device.set_selection).
  // Recreates the data source each time (its text lives in the handler); the
  // previous selection is destroyed. Needs a recent input serial — a Share
  // tap's button serial is captured in last_input_serial_.
  void set_clipboard(const std::string& utf8) noexcept override {
    if (ddm_.IsNull() || data_device_.IsNull()) {
      log::w("acl.wm.dmabuf",
             "clipboard: no wl_data_device_manager — cannot copy");
      return;
    }
    data_source_
        .Reset();  // destroy any previous source (frees the old selection)
    wl_proxy* raw =
        wl::construct<wl_data_source_traits,
                      wl_data_device_manager_traits::Op::CreateDataSource>(
            *ddm_.Get());
    if (!wl::SetupHandler(data_source_, raw)) {
      log::w("acl.wm.dmabuf", "clipboard: create data source failed");
      return;
    }
    data_source_.Get()->text = utf8;
    for (const char* m : {"text/plain;charset=utf-8", "text/plain",
                          "UTF8_STRING", "STRING", "TEXT"})
      data_source_->Offer(m);
    const std::uint32_t serial =
        last_input_serial_ != 0 ? last_input_serial_ : pointer_enter_serial_;
    data_device_->SetSelection(data_source_.Get()->GetProxy(), serial);
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    log::i("acl.wm.dmabuf", "clipboard: selection set ({} bytes, serial {})",
           utf8.size(), serial);
  }
  // Stage the text-input state and commit it. Called ONLY when the text_input
  // is enabled — after the OnEnter re-enable (a v3 enable resets all state, so
  // it must be re-sent). Surrounding text + change cause are what make the
  // compositor's IME (mutter's OSK) actually engage.
  void push_ime_state() noexcept {
    ti_.SetSurroundingText("", 0, 0);
    ti_.SetTextChangeCause(wl::ime::ChangeCause::kOther);
    const ImeContent content = ime_content(ime_type_);
    ti_.SetContentType(static_cast<wl::ime::ContentHint>(content.hint),
                       static_cast<wl::ime::ContentPurpose>(content.purpose));
    // A cursor rectangle (surface-local) is what an on-screen keyboard /
    // candidate window anchors to; gnome-shell's OSK stays hidden without one.
    // Placeholder near the bottom-center until the focused editor's real caret
    // rect is plumbed through (TODO: from InputConnection/View).
    ti_.SetCursorRectangle(to_surface(w_ / 2 - 2), to_surface(h_ * 3 / 4),
                           to_surface(4), to_surface(48));
    ti_.Commit();
  }

  int fd() noexcept override { return wl_display_get_fd(display_.Get()); }
  int repeat_fd() noexcept override {
    return keyboard_.IsNull() ? -1 : keyboard_.Get()->GetRepeatFd();
  }
  void dispatch_repeat() noexcept override {
    if (!keyboard_.IsNull())
      keyboard_.Get()->DispatchRepeat();
  }
  // Called when the wl fd is readable: read + dispatch queued events, reap
  // timing feedback, flush replies. Returns false once the toplevel closes.
  bool dispatch() noexcept override {
    // Never wait here. Another thread may read this connection on a queue of
    // its own (a driver's swapchain, or EGL): the fd then turns readable with
    // nothing for this queue, and wl_display_dispatch() would wait for an
    // event that is not coming, with the looper inside it.
    wl_display* const d = display_.Get();
    if (second_reader_wanted_ && !second_reader_.joinable())
      start_second_reader();
    bool ok = true;
    while (ok && wl_display_prepare_read(d) != 0)
      ok = wl_display_dispatch_pending(d) >= 0;
    if (ok) {
      pollfd pfd{wl_display_get_fd(d), POLLIN, 0};
      if (::poll(&pfd, 1, 0) > 0)
        ok = wl_display_read_events(d) >= 0;
      else
        wl_display_cancel_read(d);
    }
    if (!ok || wl_display_dispatch_pending(d) < 0) {
      closed_ = true;
      return false;
    }
    ping_.read();
    drain_video();  // buffer releases just dispatched may have freed a slot for
                    // a queued video frame
    presentation_.Reap();
    follow_plane();
    settle_ime();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    return !closed_;
  }
  // KWin 5.27 stopped answering the toplevel's frame callback once a
  // fullscreen window's plane covered it, though both were on the screen:
  // the views above the plane were not drawn again. So where the callback is
  // overdue and a plane is shown, the plane is asked for one. If it comes,
  // the window is on the screen and the toplevel's tick is taken. Behind
  // another window or with the screen off neither comes, and the loop stays
  // paused. Wayland thread.
  void follow_plane() noexcept {
    test_deaf_ = test_drop_callbacks_ != nullptr && video_plane_.shown();
    if (test_deaf_ && std::string_view(test_drop_callbacks_) == "all")
      return;
    if (need_frame_ || !configured_ || suspended_ || hidden_ ||
        !video_plane_.shown()) {
      overdue_since_ns_ = 0;
      plane_asked_ = false;
      return;
    }
    const std::uint64_t now = monotonic_ns();
    if (overdue_since_ns_ == 0 || overdue_count_ != frame_callbacks_) {
      if (frame_callbacks_ != overdue_count_)
        following_plane_ = false;  // the toplevel's own come again
      overdue_since_ns_ = now;
      overdue_count_ = frame_callbacks_;
      plane_asked_ = false;
    }
    if (plane_asked_) {
      if (video_plane_.callbacks() == plane_count_)
        return;
      if (!following_plane_ && !std::exchange(said_following_, true))
        log::i(kTag,
               "dmabuf present: no frame callback for the window, while its "
               "plane has them; paced by the plane's");
      following_plane_ = true;
      plane_asked_ = false;
      overdue_since_ns_ = 0;
      need_frame_ = true;
      return;
    }
    if (!following_plane_ && now - overdue_since_ns_ < kOverdueNs)
      return;
    plane_asked_ = true;
    plane_count_ = video_plane_.callbacks();
    video_plane_.ask_callback();
  }
  static std::uint64_t monotonic_ns() noexcept {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
           static_cast<std::uint64_t>(ts.tv_nsec);
  }
  bool ready() const noexcept override {
    // !suspended_: the compositor marked the toplevel not-visible
    // (xdg_toplevel.suspended) — skip producing frames it will not show. (It
    // also withholds frame callbacks, so need_frame_ stays false; this is the
    // explicit belt-and-suspenders + the resume path re-arms need_frame_.)
    // Diagnostic override presents as buffers free (no frame-callback / suspend
    // gating), since an occluded compositor sends neither — lets a post-init
    // frame reach ACL_GPU_DUMP for validation.
    if (ignore_suspend_)
      return configured_ && free_slot() >= 0;
    return configured_ && !suspended_ && free_slot() >= 0 &&
           (need_frame_ || stalled_wait_ns() == 0);
  }
  std::uint64_t ready_in_ns() const noexcept override {
    if (!configured_ || suspended_ || need_frame_)
      return 0;
    // A frame callback is outstanding, and it may already be here. Another
    // thread (a driver's swapchain, EGL) reads this connection on a queue of
    // its own; an event it reads for this queue is queued, and wakes no one,
    // since the fd is no longer readable. The caller looks again in a tick.
    const std::uint64_t wait = stalled_wait_ns();
    return wait == UINT64_MAX
               ? static_cast<std::uint64_t>(kTickMs) * 1'000'000ull
               : wait;
  }
  // A frame the producer's swapchain presents carries the frame callback (see
  // arm_external). Where a frame was dropped, the callback rides a commit of
  // ours with no buffer, which a compositor need not repaint for: Weston 15
  // does not, and the callback then comes only when something else repaints.
  // So a tick asked for that way is taken after kTickMs without the callback.
  // The time left of it, 0 once taken; UINT64_MAX where no such tick waits.
  std::uint64_t stalled_wait_ns() const noexcept {
    if (bufferless_tick_ns_ == 0)
      return UINT64_MAX;
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const std::uint64_t now =
        static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
        static_cast<std::uint64_t>(ts.tv_nsec);
    const std::uint64_t due =
        bufferless_tick_ns_ +
        static_cast<std::uint64_t>(kTickMs) * 1'000'000ull;
    return now >= due ? 0 : due - now;
  }
  int next_buffer() const noexcept override { return free_slot(); }
  std::uint32_t free_mask() const noexcept override {
    std::uint32_t mask = 0;
    for (int i = 0; i < kSlots; ++i)
      if (!slots_[i].busy)
        mask |= 1u << i;
    return mask;
  }
  const std::vector<std::uint64_t>& modifiers() const noexcept override {
    return mods_;
  }

  // Present the produced dma-buf into its free ping-pong slot: build the
  // wl_buffer once, arm the next wl_surface.frame tick, attach + damage +
  // commit + flush. Mirrors one iteration of ── Video HW-plane seam
  // (IPresenter) ─────────────────────────────────────────────────────────
  // Called from the DECODE thread: stash the frame + geometry; drain_video()
  // (Wayland thread) does the actual subsurface commit. The decoder recycles
  // frame.fd on its next receive_frame, so DUP it — we own the copy until the
  // compositor imports it in drain_video (create_immed dups on the wire). A
  // newer frame supersedes (and frees the fd of) an undrained one.
  void present_video(const gfx::DmabufFrame& frame,
                     int x,
                     int y,
                     int w,
                     int h) noexcept override {
    gfx::DmabufFrame f = frame;
    if (!gfx::dup_frame(frame, &f)) {
      f.fd = -1;  // as before for a frame with no descriptor: stashed, and
      for (gfx::DmabufFrame::Plane& p : f.planes)  // dropped when drained
        p.fd = -1;
    }
    std::lock_guard<std::mutex> lk(video_mu_);
    if (video_has_pending_)
      gfx::close_frame(&video_pending_);  // superseded
    video_pending_ = f;
    video_has_pending_ = true;
    video_x_ = x;
    video_y_ = y;
    video_w_ = w;
    video_h_ = h;
    if (video_diag_ && (++video_enq_ % 30 == 1))
      log::i(kTag, "video: enqueued {} frames from decode", video_enq_);
    // Wake the present loop so it commits this frame now — the decode thread
    // cannot touch Wayland, and the loop would otherwise sleep until the next
    // UI frame / input event (idle-UI video freeze).
    if (video_wake_fd_ >= 0) {
      std::uint64_t one = 1;
      [[maybe_unused]] auto n = ::write(video_wake_fd_, &one, sizeof(one));
    }
  }
  std::int64_t video_shown() const noexcept override {
    return video_shown_.load(std::memory_order_relaxed);
  }
  void hide_video() noexcept override {
    std::lock_guard<std::mutex> lk(video_mu_);
    video_hide_req_ = true;
    // Shown after the plane was hidden, it would stay there.
    if (video_has_pending_)
      gfx::close_frame(&video_pending_);
    video_pending_ = {};
    video_has_pending_ = false;
  }
  // The video View's on-screen rect (from the Java SurfaceView layout).
  // Overrides the decode-side origin so the plane sits where the app draws its
  // video, not at (0,0).
  void set_video_bounds(int x, int y, int w, int h) noexcept override {
    std::lock_guard<std::mutex> lk(video_mu_);
    vb_x_ = x;
    vb_y_ = y;
    vb_w_ = w;
    vb_h_ = h;
    vb_set_ = true;
  }
  void set_video_on_top(bool on_top) noexcept override {
    std::lock_guard<std::mutex> lk(video_mu_);
    video_on_top_req_ = on_top;
  }
  // Activity transition: the old screen's video SurfaceView is gone. Hide the
  // (stale) video plane, drop any pending frame, and mark the toplevel fully
  // OPAQUE again — otherwise the empty opaque-region hole from the video
  // persists on the new (non-video) screen. Runs on the present thread
  // (nSetContentView). If the new screen has its own video,
  // maybeInjectVideoSurface re-arms it.
  void reset_video_overlay() noexcept override {
    if (video_plane_.created())
      video_plane_.hide();
    {
      std::lock_guard<std::mutex> lk(video_mu_);
      if (video_has_pending_)
        gfx::close_frame(&video_pending_);
      video_has_pending_ = false;
      vb_set_ = false;
    }
    set_toplevel_opaque_hole(0, 0, 0, 0);  // full opaque
    if (surface_.Get() != nullptr && oq_dirty_) {
      surface_.Get()->Commit();
      oq_dirty_ = false;
    }
  }
  std::vector<std::uint64_t> modifiers_for(
      std::uint32_t drm_format) const noexcept override {
    return feedback_.Current().ModifiersFor(drm_format);
  }
  bool video_refused(std::uint32_t drm_format) const noexcept override {
    return drm_format != 0 &&
           video_refused_format_.load(std::memory_order_relaxed) == drm_format;
  }
  int video_wake_fd() const noexcept override { return video_wake_fd_; }
  // Present-thread: drain the wake eventfd, commit the pending video frame,
  // flush the display. Driven by the present loop's epoll on video_wake_fd() so
  // video advances independently of UI/input.
  bool pump_video() noexcept override {
    if (video_wake_fd_ >= 0) {
      std::uint64_t v;
      while (::read(video_wake_fd_, &v, sizeof(v)) > 0) {
      }
    }
    if (ping_.took_read())
      return dispatch();  // which has it all below
    drain_video();
    if (display_.Get() != nullptr) {
      while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
      }
    }
    return !closed_;
  }

  // Set the toplevel's opaque region to the whole surface MINUS the video hole.
  // Without this hint the compositor (Mutter) treats the toplevel as opaque and
  // culls the video wl_subsurface stacked below it — so the transparent hole
  // shows black instead of the video. Copy-semantics: the region may be
  // destroyed right after set. Applied on the next toplevel commit. `hw<=0`
  // clears the hole (full opaque).
  void set_toplevel_opaque_hole(int hx, int hy, int hw, int hh) noexcept {
    if (comp_.Get() == nullptr || surface_.Get() == nullptr || w_ <= 0 ||
        h_ <= 0)
      return;
    if (hx == oq_hx_ && hy == oq_hy_ && hw == oq_hw_ && hh == oq_hh_ &&
        w_ == oq_w_ && h_ == oq_h_)
      return;  // unchanged
    wl_proxy* rraw =
        wl::construct<wl_region_traits, wl_compositor_traits::Op::CreateRegion>(
            *comp_.Get());
    if (rraw == nullptr)
      return;
    wl::WlPtr<RegionH> region;
    region.Attach(rraw);
    region.Get()->Add(0, 0, surface_w(), surface_h());
    // A turned window keeps no hole: the video plane is not placed on one.
    if (hw > 0 && hh > 0 && rot_ == kRotateNone) {
      // Surface units; the hole covers every unit the video shows in.
      int sx = 0, sy = 0, sw = 0, sh = 0;
      cover(hx, hy, hw, hh, &sx, &sy, &sw, &sh);
      region.Get()->Subtract(sx, sy, sw, sh);
    }
    surface_.Get()->SetOpaqueRegion(region.Get()->GetProxy());
    oq_hx_ = hx;
    oq_hy_ = hy;
    oq_hw_ = hw;
    oq_hh_ = hh;
    oq_w_ = w_;
    oq_h_ = h_;
    oq_dirty_ = true;  // needs a toplevel commit to take effect
    if (video_diag_)
      log::i(kTag,
             "toplevel opaque region set: full {}x{} minus hole ({},{},{}x{}) "
             "— awaiting commit",
             w_, h_, hx, hy, hw, hh);
  }

  // Buffer pixels to the surface's own units, and back. The surface's units
  // are the compositor's: a window it makes 853 units wide at 150% is 1280
  // pixels of the app's.
  int to_surface(int px) const noexcept {
    return scale_120_ == 120
               ? px
               : static_cast<int>(std::lround(px * 120.0 / scale_120_));
  }
  int to_buffer(int units) const noexcept {
    return scale_120_ == 120
               ? units
               : static_cast<int>(std::lround(units * scale_120_ / 120.0));
  }
  // A point the compositor gives in the surface's units (the pointer, a
  // finger), in the app's pixels: by the window's own ratio, so that the
  // surface's far edge is the buffer's.
  // Turned first where the window is (window_rotation.h).
  void input_point(double x, double y, double* ax, double* ay) const noexcept {
    double rx = x, ry = y;
    rotate_point(rot_, surface_w(), surface_h(), x, y, &rx, &ry);
    const bool turned = rot_ != kRotateNone;
    const int rw = turned ? vp_h_ : vp_w_;
    const int rh = turned ? vp_w_ : vp_h_;
    *ax = rw > 0 ? rx * w_ / rw : rx * scale_120_ / 120.0;
    *ay = rh > 0 ? ry * h_ / rh : ry * scale_120_ / 120.0;
  }
  // The surface's size in the compositor's units: the buffer's, turned back
  // where the buffer is presented turned.
  int surface_w() const noexcept {
    return to_surface(rot_ != kRotateNone ? h_ : w_);
  }
  int surface_h() const noexcept {
    return to_surface(rot_ != kRotateNone ? w_ : h_);
  }
  // An area in buffer pixels, as the whole units that cover it.
  void cover(int x, int y, int w, int h, int* sx, int* sy, int* sw, int* sh)
      const noexcept {
    const double k = 120.0 / scale_120_;
    *sx = static_cast<int>(std::floor(x * k));
    *sy = static_cast<int>(std::floor(y * k));
    *sw = static_cast<int>(std::ceil((x + w) * k)) - *sx;
    *sh = static_cast<int>(std::ceil((y + h) * k)) - *sy;
  }

  // The window is drawn at the display's scale: a buffer of the surface's
  // size times the scale, which a wp_viewport tells the compositor is the
  // surface's size. Drawn one pixel a unit, an app at 150% had its buffer
  // stretched by the compositor, and its interface, laid out for the density
  // of the scale, came out half again too large on top. With no viewporter a
  // scale cannot be said, and the window is drawn one pixel a unit.
  // The wp_viewport that says the surface's size apart from its buffer's.
  // Made when the window is first drawn at a scale other than one.
  bool make_surface_viewport() noexcept {
    if (!surface_viewport_.IsNull())
      return true;
    if (viewporter_.IsNull())
      return false;
    wl_proxy* raw = wl::construct<vp::wp_viewport_traits,
                                  vp::wp_viewporter_traits::Op::GetViewport>(
        *viewporter_.Get(), surface_.Get()->GetProxy());
    if (raw == nullptr)
      return false;
    surface_viewport_.Attach(raw);
    return true;
  }

  void setup_scale() noexcept {
    scale_120_ = display_scale();
    wanted_120_ = scale_120_;
    // Hear of the scale the compositor wants from here on (take_scale).
    if (!frac_scale_mgr_.IsNull() && !viewporter_.IsNull()) {
      if (wl::SetupHandler(
              frac_scale_,
              wl::construct<fs::wp_fractional_scale_v1_traits,
                            fs::wp_fractional_scale_manager_v1_traits::Op::
                                GetFractionalScale>(
                  *frac_scale_mgr_.Get(), surface_.Get()->GetProxy())))
        frac_scale_.Get()->preferred_120 = &preferred_120_;
    }
    if (scale_120_ == 120)
      return;
    if (make_surface_viewport()) {
      log::i(kTag, "dmabuf present: drawn at scale {:.2f}", scale_120_ / 120.0);
      return;
    }
    log::w(kTag,
           "dmabuf present: no wp_viewporter; drawn at one pixel a unit, not "
           "at scale {:.2f}",
           scale_120_ / 120.0);
    scale_120_ = 120;
    wanted_120_ = 120;
  }

  // Damage the whole surface. In buffer pixels where the compositor has
  // wl_surface.damage_buffer (version 4), which is what a scaled surface
  // needs; in the surface's units before that.
  void damage_all() noexcept {
    if (comp_bound_ver_ >= 4)
      surface_.Get()->DamageBuffer(0, 0, w_, h_);
    else
      surface_.Get()->Damage(0, 0, surface_w(), surface_h());
  }

  // The surface's size from the buffer's. Takes effect with the next commit.
  void fit_surface_scale() noexcept {
    if (surface_viewport_.Get() == nullptr || w_ <= 0 || h_ <= 0)
      return;
    const int sw = std::max(surface_w(), 1);
    const int sh = std::max(surface_h(), 1);
    if (sw == vp_w_ && sh == vp_h_)
      return;
    surface_viewport_.Get()->SetDestination(sw, sh);
    vp_w_ = sw;
    vp_h_ = sh;
  }

  // An app that hides its system bars is given a fullscreen window where
  // window_rotation.h says so; one that shows them again gets its window
  // back. The compositor answers with a configure, and the size it names
  // is taken up as any other.
  void fit_fullscreen() noexcept {
    if (xdg_toplevel_.Get() == nullptr)
      return;
    const bool want =
        fullscreen_for(fullscreen_mode_, fullscreen_wanted(), fills_);
    if (want == fullscreen_asked_)
      return;
    fullscreen_asked_ = want;
    if (want)
      xdg_toplevel_.Get()->SetFullscreen(nullptr);
    else
      xdg_toplevel_.Get()->UnsetFullscreen();
    log::i(kTag, "window {} fullscreen", want ? "asked to be" : "no longer");
  }

  // The screen stays on while the app asks, and the window is there.
  void follow_keep_screen_on() noexcept override {
    if (surface_.Get() == nullptr || closed_)
      return;
    const bool on = keep_screen_on() && !hidden_;
    if (!idle_.hold(registry_, surface_.Get()->GetProxy(), on))
      return;
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    log::i(kTag, "the screen {}", on ? "is kept on" : "may time out again");
  }

  // Say what the window is: the toplevel's own rectangle. Left unsaid, the
  // geometry is the bounding box of the surface and its subsurfaces, and the
  // video plane is one: a video laid out past the window's edge, or still at
  // its place from before a resize, made the window look larger, and a
  // compositor that sizes a floating window by its geometry (sway) then
  // configured it to that. Takes effect with the next commit.
  void fit_window_geometry() noexcept {
    if (xdg_surface_.Get() == nullptr || w_ <= 0 || h_ <= 0 ||
        (w_ == geom_w_ && h_ == geom_h_))
      return;
    xdg_surface_.Get()->SetWindowGeometry(0, 0, surface_w(), surface_h());
    geom_w_ = w_;
    geom_h_ = h_;
  }

  // The surface changed size: the opaque region was built for the old one.
  // Applied with the next commit, like any other change to it.
  void refit_opaque_region() noexcept {
    if (oq_hx_ >= 0 && (w_ != oq_w_ || h_ != oq_h_))
      set_toplevel_opaque_hole(oq_hx_, oq_hy_, oq_hw_, oq_hh_);
  }

  // Wayland-thread: lazily create the plane and present the pending video
  // frame. Called each present tick (submit/keepalive/dispatch).
  void drain_video() noexcept {
    gfx::DmabufFrame frame{};
    bool has = false, hide = false, on_top = false;
    int x = 0, y = 0, w = 0, h = 0;
    {
      std::lock_guard<std::mutex> lk(video_mu_);
      has = video_has_pending_;
      video_has_pending_ = false;
      hide = video_hide_req_;
      video_hide_req_ = false;
      on_top = video_on_top_req_;
      // Moved, its hold with it: kept here too, a buffer the compositor had
      // given back stayed taken until the next frame came.
      frame = std::exchange(video_pending_, {});
      x = video_x_;
      y = video_y_;
      w = video_w_;
      h = video_h_;
      if (vb_set_) {
        x = vb_x_;
        y = vb_y_;
        w = vb_w_;
        h = vb_h_;
      }  // View bounds win over decode origin
    }
    if (hide && video_plane_.created())
      video_plane_.hide();
    if (!has) {
      replace_video(x, y, w, h);
      return;
    }
    // From here the frame's descriptor is ours to close on every way out.
    if (subcomp_.Get() == nullptr || comp_.Get() == nullptr ||
        surface_.Get() == nullptr) {
      gfx::close_frame(&frame);
      return;
    }
    // A format or modifier the compositor does not advertise is a protocol
    // error that ends the connection, and the app with it. The frame is
    // dropped instead: the app plays on with no picture, as it does under
    // --split, where the broker refuses the same frame.
    {
      const std::vector<std::uint64_t> mods = modifiers_for(frame.drm_format);
      if (std::find(mods.begin(), mods.end(), frame.modifier) == mods.end()) {
        if (video_refused_format_.exchange(frame.drm_format,
                                           std::memory_order_relaxed) !=
            frame.drm_format) {
          log::w(kTag,
                 "video HW-plane: the compositor does not advertise format "
                 "0x{:x} modifier 0x{:x} ({} modifier(s) for the format); "
                 "frames of it are dropped",
                 frame.drm_format, frame.modifier, mods.size());
        }
        gfx::close_frame(&frame);
        return;
      }
    }
    if (!video_plane_.created()) {
      std::string err;
      if (!video_plane_.create(
              *comp_.Get(), *subcomp_.Get(), *surface_.Get(), viewporter_.Get(),
              color_manager_.Get(),
              [this]() -> wl_proxy* { return feedback_.CreateParams(); },
              &err)) {
        log::w(kTag, "video HW-plane: subsurface create failed: {}", err);
        gfx::close_frame(&frame);
        return;
      }
      log::i(kTag, "video HW-plane: wl_subsurface created (viewport={})",
             viewporter_.Get() != nullptr);
      video_plane_.set_diag(video_diag_);
    }
    // The app places the video SurfaceView at (x,y,w,h) per its resize mode
    // (media3 AspectRatioFrameLayout sizes it larger + offset for ZOOM, e.g.
    // 2560x1440 @ -640,0). The buffer maps to that full rect; CLAMP it to the
    // window [0,0,w_,h_] and SOURCE-CROP the buffer to the visible portion, so
    // the video fills the on-screen video area without the subsurface spilling
    // past the window edges onto the desktop (subsurfaces aren't clipped by the
    // parent).
    // place_video() also keeps the crop inside the buffer and non-empty:
    // wp_viewport answers anything else with a protocol error, and under
    // --split the rectangle is the app process's.
    // The source is placed in the picture, which starts at (crop_x, crop_y)
    // in the buffer.
    const VideoPlacement place =
        place_video(x, y, w, h, w_ > 0 ? w_ : w, h_ > 0 ? h_ : h, frame.width,
                    frame.height);
    if (!place.visible) {
      gfx::close_frame(&frame);
      return;
    }
    const int vx = place.x, vy = place.y, vw = place.w, vh = place.h;
    const double sx = place.sx + frame.crop_x, sy = place.sy + frame.crop_y;
    const double sw = place.sw, sh = place.sh;
    placed_ = {x, y, w, h, w_, h_};
    placed_buf_w_ = frame.width;
    placed_buf_h_ = frame.height;
    placed_crop_x_ = frame.crop_x;
    placed_crop_y_ = frame.crop_y;
    if (video_diag_) {
      static std::uint64_t gdbg = 0;
      if (gdbg++ % 60 == 0)
        log::i(kTag,
               "video geometry: app=({},{},{}x{}) -> vis pos=({},{}) dst={}x{} "
               "src=({:.0f},{:.0f},{:.0f}x{:.0f}) buf={}x{}",
               x, y, w, h, vx, vy, vw, vh, sx, sy, sw, sh, frame.width,
               frame.height);
    }
    // The plane is placed in the parent surface's units.
    video_plane_.set_position(to_surface(vx), to_surface(vy));
    video_plane_.set_source_dest(sx, sy, sw, sh, std::max(to_surface(vw), 1),
                                 std::max(to_surface(vh), 1));
    // Over the app's surface or under it, as asked. Applied by the commit of
    // the toplevel below, as the position is.
    if (on_top != video_on_top_) {
      video_plane_.stack(on_top);
      video_on_top_ = on_top;
      log::i(kTag, "video HW-plane: stacked {} the app's surface",
             on_top ? "over" : "under");
    }
    // Tell the compositor the video's on-screen rect is a transparent hole (so
    // it doesn't cull the subsurface below the toplevel and show black through
    // the punch). A plane over the toplevel has no hole: the toplevel is whole
    // under it.
    if (on_top)
      set_toplevel_opaque_hole(0, 0, 0, 0);
    else
      set_toplevel_opaque_hole(vx, vy, vw, vh);
    if (video_plane_.present(frame))  // create_immed dups the fds on the wire
      video_shown_.fetch_add(1, std::memory_order_relaxed);
    gfx::close_frame(&frame);  // drop our owned dups
    // wl_subsurface.set_position/stacking + the opaque region are applied on
    // the PARENT commit. Commit the toplevel every video frame
    // (ACL_VIDEO_PARENT_COMMIT) so the below-placement stays applied even when
    // the UI is idle and the main present isn't committing.
    (void)oq_dirty_;
    oq_dirty_ = false;
    surface_.Get()->Commit();
    (void)video_plane_.take_pos_dirty();
  }

  // The app moved or resized its video View, or the window changed size,
  // and no new frame is coming to carry the change: a paused video, or one
  // that has ended. Place the frame that is on the plane again. Before this
  // the picture stayed where its last frame had put it.
  void replace_video(int x, int y, int w, int h) noexcept {
    if (!video_plane_.created() || !video_plane_.shown() || placed_buf_w_ == 0)
      return;
    const std::array<int, 6> want{x, y, w, h, w_, h_};
    if (want == placed_)
      return;
    placed_ = want;
    const VideoPlacement place =
        place_video(x, y, w, h, w_ > 0 ? w_ : w, h_ > 0 ? h_ : h, placed_buf_w_,
                    placed_buf_h_);
    if (!place.visible)
      return;
    video_plane_.set_position(to_surface(place.x), to_surface(place.y));
    video_plane_.set_source_dest(place.sx + placed_crop_x_,
                                 place.sy + placed_crop_y_, place.sw, place.sh,
                                 std::max(to_surface(place.w), 1),
                                 std::max(to_surface(place.h), 1));
    if (video_on_top_)
      set_toplevel_opaque_hole(0, 0, 0, 0);
    else
      set_toplevel_opaque_hole(place.x, place.y, place.w, place.h);
    video_plane_.commit_geometry();
    oq_dirty_ = false;
    surface_.Get()->Commit();  // position and opaque region are the parent's
    (void)video_plane_.take_pos_dirty();
  }

  // present_loop_dynamic, minus the poll (the Looper owns the wait).
  bool submit(const gfx::DmabufFrame& frame, int slot = -1) noexcept override {
    drain_video();
    if (frame.fd < 0)
      return false;
    // Pin to the slot the frame was rendered into so the wl_buffer↔dma-buf
    // pairing is fixed (each slot's wl_buffer is permanently bound to its first
    // fd). If it is somehow still held by the compositor, drop the frame rather
    // than present a busy buffer.
    const int s = (slot >= 0 && slot < kSlots) ? slot : free_slot();
    if (s < 0 || slots_[s].busy)
      return false;
    // A slot's wl_buffer wraps the dma-buf it was built from. A producer that
    // puts another buffer in the slot (a GL window recreated by the app, a
    // gbm surface rotating its buffers) needs a new one, or the old picture
    // is what gets shown. A dma-buf's inode number is its identity.
    const std::uint64_t identity = dmabuf_identity(frame.fd);
    if (slots_[s].built && identity != 0 && slots_[s].identity != identity) {
      slots_[s].handler.Destroy();
      slots_[s].built = false;
    }
    if (!slots_[s].built && !build_slot(s, frame))
      return false;
    slots_[s].identity = identity;
    // The surface is the size of what is on it. take_resize() may have set
    // the compositor's size for a producer that then kept its own (a --split
    // child that does not follow a resize); damage and the opaque region go
    // by the frame.
    w_ = static_cast<int>(frame.width);
    h_ = static_cast<int>(frame.height);
    fit_surface_scale();
    fit_window_geometry();
    // The toplevel is ARGB (for the video hole-punch). Mark it fully OPAQUE by
    // default so a normal app isn't accidentally alpha-blended (the compositor
    // treats it opaque, as with the old XRGB). The video path later overrides
    // this with full-minus-hole. Runs once (oq_hx_ starts at -1).
    if (oq_hx_ < 0 && w_ > 0 && h_ > 0)
      set_toplevel_opaque_hole(0, 0, 0, 0);
    else
      refit_opaque_region();  // a frame of another size (a --split resize)
    if (frame_index_ == 0)
      log::i(
          kTag,
          "dmabuf present(A): {}x{} {} modifier=0x{:x} {} plane(s), {} buffers",
          frame.width, frame.height, frame.modifier_tiled ? "tiled" : "linear",
          frame.modifier, frame.plane_count, kSlots);
    if (wl_proxy* raw =
            wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                *surface_.Get()))
      frame_._SetProxy(raw);
    slots_[s].busy = true;
    need_frame_ = false;
    if (content_ns_ != 0) {
      const auto index = static_cast<std::uint32_t>(frame_index_);
      contents_[index % contents_.size()] = {index,
                                             std::exchange(content_ns_, 0)};
    }
    presentation_.Arm(
        surface_.Get()->GetProxy(),
        static_cast<std::uint32_t>(frame_index_));  // before commit
    surface_.Get()->Attach(slots_[s].handler.GetProxy(), 0, 0);
    damage_all();
    surface_.Get()->Commit();
    last_slot_ = s;
    ++frame_index_;
    count_frame(frame.width, frame.height);
    follow_plane();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    return true;
  }
  // A frame the producer's swapchain has already attached and committed (see
  // IPresenter::submit_external). The frame callback and the feedback ride on
  // a commit of ours that carries no buffer; the one-pixel damage is there
  // because a commit that changes nothing does not make every compositor
  // repaint, and without a repaint the callback never comes.
  bool submit_external(int width, int height) noexcept override {
    drain_video();
    if (closed_ || !configured_ || width <= 0 || height <= 0)
      return false;
    w_ = width;
    h_ = height;
    fit_window_geometry();
    if (oq_hx_ < 0)
      set_toplevel_opaque_hole(0, 0, 0, 0);
    else
      refit_opaque_region();
    if (frame_index_ == 0)
      log::i(kTag,
             "dmabuf present(A): {}x{} presented by the producer (swapchain or "
             "EGL window)",
             width, height);
    external_ = true;
    bufferless_tick_ns_ = 0;
    if (ext_armed_) {
      // The callback and the feedback went with the producer's commit; this
      // one only applies the geometry.
      ext_armed_ = false;
      surface_.Get()->Commit();
      while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
      }
    } else {
      commit_external(/*feedback=*/true);
    }
    ++frame_index_;
    count_frame(static_cast<std::uint32_t>(width),
                static_cast<std::uint32_t>(height));
    return true;
  }
  void arm_external() noexcept override {
    if (closed_ || !configured_)
      return;
    bufferless_tick_ns_ = 0;
    if (wl_proxy* raw =
            wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                *surface_.Get()))
      frame_._SetProxy(raw);
    need_frame_ = false;
    presentation_.Arm(surface_.Get()->GetProxy(),
                      static_cast<std::uint32_t>(frame_index_));
    ext_armed_ = true;
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
  }
  void commit_external(bool feedback) noexcept {
    if (wl_proxy* raw =
            wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                *surface_.Get()))
      frame_._SetProxy(raw);
    need_frame_ = false;
    if (feedback)
      presentation_.Arm(surface_.Get()->GetProxy(),
                        static_cast<std::uint32_t>(frame_index_));
    surface_.Get()->Damage(0, 0, 1, 1);
    surface_.Get()->Commit();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
  }
  // Keep the loop alive after a dropped frame (see IPresenter::keepalive).
  // Re-arm the wl_surface.frame callback and re-present the LAST submitted
  // buffer (re-attach + damage + commit) so the compositor schedules another
  // frame-done tick — a bare commit with no attach does not make some
  // compositors (weston) repaint, so the buffer must be re-attached. Otherwise
  // a single traversal that fails to submit() strands the vsync loop forever.
  // Only meaningful once a real frame has been shown.
  bool keepalive() noexcept override {
    drain_video();    // video plays at its own cadence, independent of app UI
                      // frames
    if (external_) {  // the swapchain owns the buffers: nothing to re-attach
      if (closed_ || !configured_)
        return false;
      // The tick goes with a commit that has no buffer (see stalled_wait_ns).
      timespec ts{};
      clock_gettime(CLOCK_MONOTONIC, &ts);
      bufferless_tick_ns_ =
          static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
          static_cast<std::uint64_t>(ts.tv_nsec);
      if (ext_armed_ && !need_frame_) {
        // A callback is already asked for, for the producer's coming commit.
        // Commit it now as well, for where that frame is not presented.
        surface_.Get()->Damage(0, 0, 1, 1);
        surface_.Get()->Commit();
        while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
        }
      } else {
        commit_external(/*feedback=*/false);
      }
      return true;
    }
    if (closed_ || !configured_ || last_slot_ < 0 || !slots_[last_slot_].built)
      return false;
    if (wl_proxy* raw =
            wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                *surface_.Get()))
      frame_._SetProxy(raw);
    need_frame_ = false;
    slots_[last_slot_].busy =
        true;  // compositor reads it again; released on the next real submit
    surface_.Get()->Attach(slots_[last_slot_].handler.GetProxy(), 0, 0);
    damage_all();
    surface_.Get()->Commit();
    while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
    }
    return true;
  }
  bool closed() const noexcept override { return closed_; }

  // ── GL mode: a4l owns the Looper + vsync clock; Mesa owns the surface's
  // buffers/commit ──
  // a4l opens at its own size. A compositor that wants another one says so
  // in a configure, the first included (a tiling compositor's tile).
  bool take_resize(int* width, int* height) noexcept override {
    sizes_taken_ = true;
    // A configure of 0x0 leaves the size to a4l, within the bounds sent
    // with it (toplevel_bounds.h).
    int bw = 0, bh = 0;
    if (size_within_bounds(asked_w_, asked_h_, surface_w(), surface_h(),
                           bounds_w_, bounds_h_, &bw, &bh)) {
      asked_w_ = bw;
      asked_h_ = bh;
    }
    if (asked_w_ <= 0 || asked_h_ <= 0 || asked_w_ > kMaxToplevelDim ||
        asked_h_ > kMaxToplevelDim)
      return false;
    fit_fullscreen();
    // An app that asked for landscape is shown turned on an upright window
    // that fills its screen (window_rotation.h).
    const int rot =
        comp_bound_ver_ >= 2
            ? rotation_for(rotation_wanted(), asked_w_, asked_h_, fills_)
            : kRotateNone;
    if (asked_w_ == taken_w_ && asked_h_ == taken_h_ && rot == rot_)
      return false;
    taken_w_ = asked_w_;
    taken_h_ = asked_h_;
    frames_since_size_.store(0, std::memory_order_relaxed);
    if (rot != rot_) {
      log::i(kTag, "window {}x{} units: picture turned {} (was {})", asked_w_,
             asked_h_, rot * 90, rot_ * 90);
      rot_ = rot;
      surface_.Get()->SetBufferTransform(static_cast<std::uint32_t>(rot));
      // The geometry and the opaque region are said
      // again: the same buffer is another shape of window now. (The
      // surface keeps its size, and so the viewport its destination.)
      geom_w_ = geom_h_ = 0;
      oq_w_ = oq_h_ = 0;
    }
    // The compositor asks in its units; the app draws in pixels, and in the
    // turned shape where the picture is turned.
    w_ = to_buffer(rot_ != kRotateNone ? asked_h_ : asked_w_);
    h_ = to_buffer(rot_ != kRotateNone ? asked_w_ : asked_h_);
    fit_w_ = w_;
    fit_h_ = h_;
    refit_opaque_region();
    // GL mode (Mesa attaches the buffers; submit() is never called): the
    // geometry and the surface's size go with the size taken. Otherwise they
    // go by the frame, and before the first frame there is none to go by.
    if (frame_index_ == 0 || mesa_attaches_) {
      fit_surface_scale();
      fit_window_geometry();
    }
    *width = w_;
    *height = h_;
    return true;
  }
  // The compositor wants the window drawn at another scale than it is: a
  // window moved to an output of another scale, or an output whose scale was
  // changed. The window keeps its size in the compositor's units and its
  // buffer changes: the next take_resize reports the buffer's new size.
  // A window larger than may be drawn (window_limit) is drawn at a smaller
  // scale than the compositor wants.
  bool take_scale(int* scale_120) noexcept override {
    int want = preferred_120_;
    // A compositor with no wp_fractional_scale_manager_v1 (cage) does not say.
    // There the output's scale is read again, as it was at start, when the
    // compositor gives the window another size: a kiosk's or a tile's window
    // is resized with its output's scale. Once per size, as take_resize takes
    // the size next.
    if (frac_scale_.IsNull() && asked_w_ > 0 && asked_h_ > 0 &&
        (asked_w_ != taken_w_ || asked_h_ != taken_h_)) {
      int ow = 0, oh = 0, os = 0;
      if (query_display(ow, oh, os))
        want = os;
    }
    if (want >= 60 && want <= 1200)
      wanted_120_ = want;
    // The size in units is the compositor's latest, which comes with the
    // scale when it resizes the window for it; else the one drawn at.
    const int uw = asked_w_ > 0 ? asked_w_ : surface_w();
    const int uh = asked_h_ > 0 ? asked_h_ : surface_h();
    const int limit = window_limit(static_cast<int>(std::min<long long>(
        static_cast<long long>(std::max(uw, uh)) * wanted_120_ / 120,
        std::numeric_limits<int>::max())));
    want = scale_within(limit, wanted_120_, uw, uh);
    if (want == scale_120_)
      return false;
    if (!make_surface_viewport()) {
      preferred_120_ = 0;  // no viewporter: a scale cannot be said
      wanted_120_ = scale_120_;
      return false;
    }
    if (want != wanted_120_)
      log::i(kTag, "dmabuf present: no more than {} pixels can be drawn",
             limit);
    log::i(kTag, "dmabuf present: scale {:.2f} -> {:.2f} ({}x{} units)",
           scale_120_ / 120.0, want / 120.0, uw, uh);
    scale_120_ = want;
    asked_w_ = uw;
    asked_h_ = uh;
    taken_w_ = 0;
    taken_h_ = 0;
    *scale_120 = want;
    return true;
  }
  void* gl_display() noexcept override { return display_.Get(); }
  void* gl_surface() noexcept override {
    return surface_.IsNull() ? nullptr
                             : static_cast<void*>(surface_.Get()->GetProxy());
  }
  // Ask the compositor for presentation feedback on the toplevel's NEXT commit
  // (Mesa's eglSwapBuffers) so OnPresented updates last_present_ns_/refresh_ns_
  // -> frame_time_ns().
  void arm_present() noexcept override {
    mesa_attaches_ = true;
    count_frame(0, 0);
    if (!surface_.IsNull())
      presentation_.Arm(surface_.Get()->GetProxy(),
                        static_cast<std::uint32_t>(frame_index_++));
  }
  // Pump events until the first xdg configure arrives (the GL device is built
  // on the configured toplevel surface). Bounded so a broken compositor can't
  // hang the boot.
  void release_shell_id() noexcept override {
    if (ivi_surface_.IsNull())
      return;
    ivi_surface_.Reset();
    // Wait for the compositor to have taken the destroy: the next window
    // asks for the id on a connection of its own.
    (void)wl::RoundtripWithTimeout(display_.Get());
    log::i(kTag, "dmabuf present: ivi_surface id={} released", ivi_id_);
  }

  // xdg-shell: the toplevel and its xdg_surface are destroyed, which unmaps
  // the window, and the buffer is taken off the wl_surface, which a new
  // xdg_surface needs. show_window makes them again. A commit with no buffer
  // on the toplevel kept would do by the protocol, but not every compositor
  // then sends the configure that says the window may be drawn to again.
  bool hide_window() noexcept override {
    if (hidden_)
      return true;
    if (shell_kind_ != ShellKind::Xdg || xdg_toplevel_.Get() == nullptr ||
        surface_.Get() == nullptr || closed_)
      return false;
    hidden_ = true;
    configured_ = false;
    need_frame_ = false;
    follow_keep_screen_on();
    export_.drop();
    xdg_toplevel_.Reset();
    xdg_surface_.Reset();
    surface_.Get()->Attach(nullptr, 0, 0);
    surface_.Get()->Commit();
    (void)dispatch();  // flushes
    log::i(kTag, "the window is taken off the screen; the app runs on");
    return !closed_;
  }
  // A new toplevel on the same surface, as at the start: what it is called,
  // the first commit with no buffer, and the configure that answers it.
  bool show_window() noexcept override {
    if (!hidden_)
      return !closed_;
    if (closed_ || surface_.Get() == nullptr)
      return false;
    hidden_ = false;
    if (!create_xdg_role()) {
      closed_ = true;
      return false;
    }
    fullscreen_asked_ = false;
    fit_fullscreen();
    surface_.Get()->Commit();
    // Not a roundtrip: by now another thread may read the connection (EGL, a
    // driver's swapchain), and dispatch() is what reads it beside one.
    for (int i = 0; i < 400 && dispatch() && !configured_; ++i) {
      pollfd pfd{wl_display_get_fd(display_.Get()), POLLIN, 0};
      (void)::poll(&pfd, 1, 5);
    }
    log::i(kTag, "the window is back on the screen{}",
           configured_ ? "" : "; the compositor has not said at what size");
    return configured_;
  }

  bool wait_configured(int timeout_ms) noexcept override {
    for (int i = 0; i < timeout_ms / 10 && !configured_ && !closed_; ++i)
      (void)wl::RoundtripWithTimeout(display_.Get());
    return configured_;
  }

  // Connect, bind (wl_compositor / xdg_wm_base / zwp_linux_dmabuf_v1), learn
  // the advertised modifiers, create the surface + xdg_toplevel, and
  // commit-for-configure. Shared by the static and animated present paths.
  bool setup(std::string_view title, std::string_view app_id) noexcept {
    title_ = std::string(title);
    app_id_ = std::string(app_id);
    shell_kind_ = shell_from_env();
    agl_role_ = agl_role_from_env();
    ivi_id_ = ivi_surface_id_from_env();
    if (shell_kind_ != ShellKind::Xdg)
      log::i(kTag, "dmabuf present: ACL_WL_SHELL selects {} shell",
             shell_global_name());
    if (!display_.Connect(nullptr)) {
      log::w(kTag, "dmabuf present: no Wayland display (WAYLAND_DISPLAY)");
      return false;
    }
    if (!registry_.Create(display_.Get())) {
      log::w(kTag, "dmabuf present: wl_registry unavailable");
      return false;
    }
    registry_.OnGlobal([this](wl::CRegistry&, std::uint32_t name,
                              std::string_view iface, std::uint32_t ver) {
      if (export_.see(iface, name, ver) || idle_.see(iface, name, ver))
        return;
      if (iface == wl_compositor_traits::interface_name) {
        comp_name_ = name;
        comp_ver_ = ver;
      } else if (iface == wl_subcompositor_traits::interface_name) {
        subcomp_name_ = name;
        subcomp_ver_ = ver;
      } else if (iface == vp::wp_viewporter_traits::interface_name) {
        vpr_name_ = name;
        vpr_ver_ = ver;
      } else if (iface ==
                 fs::wp_fractional_scale_manager_v1_traits::interface_name) {
        fsm_name_ = name;
        fsm_ver_ = ver;
      } else if (iface == cr::wp_color_representation_manager_v1_traits::
                              interface_name) {
        color_name_ = name;
        color_ver_ = ver;
      } else if (iface == wl_shm_traits::interface_name) {
        shm_name_ = name;
        shm_ver_ = ver;
      } else if (iface == xdg_wm_base_traits::interface_name) {
        xdg_name_ = name;
        xdg_ver_ = ver;
      } else if (iface == dmabuf::zwp_linux_dmabuf_v1_traits::interface_name) {
        feedback_.Record(name, ver);
      } else if (iface == presentation_time::client::wp_presentation_traits::
                              interface_name) {
        presentation_.Record(name, ver);
      } else if (iface == wl_seat_traits::interface_name) {
        seat_name_ = name;
        seat_ver_ = ver;
      } else if (iface == wl_data_device_manager_traits::interface_name) {
        ddm_name_ = name;
        ddm_ver_ = ver;
      } else if (iface ==
                 text_input_unstable_v3::client::
                     zwp_text_input_manager_v3_traits::interface_name) {
        ti_name_ = name;
        ti_ver_ = ver;
      } else if (iface == agl::agl_shell_traits::interface_name) {
        agl_name_ = name;
        agl_ver_ = ver;
      } else if (iface == ivi::ivi_application_traits::interface_name) {
        ivi_name_ = name;
        ivi_ver_ = ver;
      } else if (iface == fsh::zwp_fullscreen_shell_v1_traits::interface_name) {
        fsh_name_ = name;
        fsh_ver_ = ver;
      } else if (iface == wl_output_traits::interface_name) {
        if (output_name_ == 0) {
          output_name_ = name;
          output_ver_ = ver;
        }
      }
    });
    if (!wl::RoundtripWithTimeout(display_.Get())) {
      log::w(kTag, "dmabuf present: registry roundtrip failed");
      return false;
    }
    if (comp_name_ == 0) {
      log::w(kTag, "dmabuf present: wl_compositor not advertised");
      return false;
    }
    if (!shell_global_present()) {
      log::w(kTag, "dmabuf present: {} not advertised by the compositor",
             shell_global_name());
      return false;
    }
    comp_bound_ver_ = std::min(comp_ver_, wl_compositor_traits::version);
    if (wl_proxy* raw =
            registry_.Bind<wl_compositor_traits>(comp_name_, comp_bound_ver_))
      comp_.Attach(raw);
    else
      return false;
    // wl_subcompositor is optional (the video HW-plane path). Bind it when
    // advertised so a SubsurfacePlane can put decoded video on its own
    // subsurface; absent it, video has no plane.
    if (subcomp_name_ != 0) {
      if (wl_proxy* raw = registry_.Bind<wl_subcompositor_traits>(
              subcomp_name_,
              std::min(subcomp_ver_, wl_subcompositor_traits::version)))
        subcomp_.Attach(raw);
    }
    // wp_viewporter is optional too — used to scale the video plane's buffer to
    // the View bounds.
    if (vpr_name_ != 0) {
      if (wl_proxy* raw = registry_.Bind<vp::wp_viewporter_traits>(
              vpr_name_, std::min(vpr_ver_, vp::wp_viewporter_traits::version)))
        viewporter_.Attach(raw);
    }
    // wp_fractional_scale_manager_v1 is optional: with it the window follows
    // a change of scale while it is up (take_scale).
    if (fsm_name_ != 0) {
      if (wl_proxy* raw =
              registry_.Bind<fs::wp_fractional_scale_manager_v1_traits>(
                  fsm_name_,
                  std::min(fsm_ver_,
                           fs::wp_fractional_scale_manager_v1_traits::version)))
        frac_scale_mgr_.Attach(raw);
    }
    // wp_color_representation is optional as well: where it is, the video
    // plane says which matrix its frames want. What the compositor supports
    // arrives as events, before the first frame is shown.
    if (color_name_ != 0)
      (void)wl::BindHandler<cr::wp_color_representation_manager_v1_traits>(
          registry_, color_manager_, color_name_, color_ver_);
    // Bind xdg_wm_base whenever present: the Xdg shell needs it, and Agl falls
    // back to it.
    if (xdg_name_ != 0 && !wl::BindHandler<xdg_wm_base_traits>(
                              registry_, xdg_wm_base_, xdg_name_, xdg_ver_))
      return false;
    // Bind the first wl_output (agl set_background / fullscreen present_surface
    // target it).
    if (output_name_ != 0)
      output_ = registry_.Bind<wl_output_traits>(
          output_name_, std::min(output_ver_, wl_output_traits::version));
    // Bind the selected non-xdg shell global.
    if (shell_kind_ == ShellKind::Agl && agl_name_ != 0) {
      if (wl::BindHandler<agl::agl_shell_traits>(registry_, agl_, agl_name_,
                                                 agl_ver_))
        need_agl_bound_ =
            true;  // wait for bound_ok/bound_fail before set_background
    } else if (shell_kind_ == ShellKind::Ivi && ivi_name_ != 0) {
      // ivi_application is version 1, event-less: attach a bare proxy for
      // surface_create.
      if (wl_proxy* raw = registry_.Bind<ivi::ivi_application_traits>(
              ivi_name_,
              std::min(ivi_ver_, ivi::ivi_application_traits::version)))
        ivi_app_.Attach(raw);
    } else if (shell_kind_ == ShellKind::Simple && fsh_name_ != 0) {
      (void)wl::BindHandler<fsh::zwp_fullscreen_shell_v1_traits>(
          registry_, fsh_, fsh_name_, fsh_ver_);
    }
    if (!feedback_.Bind(registry_, this)) {
      log::w(kTag, "dmabuf present: zwp_linux_dmabuf_v1 bind failed");
      return false;
    }
    (void)presentation_.Bind(registry_,
                             this);  // wp_presentation (optional; timing only)
    // wl_seat → pointer/keyboard (created on the capabilities event), and
    // text-input-v3.
    if (seat_name_ != 0 && wl::BindHandler<wl_seat_traits>(
                               registry_, seat_, seat_name_, seat_ver_)) {
      seat_.Get()->app_ = this;
      seat_.Get()->pointer_slot_ = &pointer_;
      seat_.Get()->keyboard_slot_ = &keyboard_;
      seat_.Get()->touch_slot_ = &touch_;
      // wl_shm (only for the cursor theme) + the cursor manager, so the pointer
      // gets a cursor on enter (this presenter owns no wl_shm otherwise).
      // Best-effort: no shm/theme -> no cursor.
      if (shm_name_ != 0 &&
          wl::BindHandler<wl_shm_traits>(registry_, shm_, shm_name_, shm_ver_))
        cursor_ready_ =
            cursor_.Init(shm_.Get()->GetProxy(), comp_.Get()->GetProxy());
      if (!cursor_ready_)
        log::w(kTag, "dmabuf present: no cursor (wl_shm/theme unavailable)");
      // wl_data_device_manager → the seat's wl_data_device, for clipboard
      // set_selection (Share). The manager is event-less, so attach a bare
      // proxy (like wl_compositor); the data_device has events (paste/DnD,
      // ignored) so it goes through SetupHandler.
      if (ddm_name_ != 0) {
        if (wl_proxy* mgr = registry_.Bind<wl_data_device_manager_traits>(
                ddm_name_,
                std::min(ddm_ver_, wl_data_device_manager_traits::version))) {
          ddm_.Attach(mgr);
          if (wl_proxy* dd = wl::construct<
                  wl_data_device_traits,
                  wl_data_device_manager_traits::Op::GetDataDevice>(
                  *ddm_.Get(), seat_.Get()->GetProxy()))
            (void)wl::SetupHandler(data_device_, dd);
        }
      }
    }
    if (want_ime_ && ti_name_ != 0 && !seat_.IsNull()) {
      ti_.Record(ti_name_, ti_ver_);
      ime_bound_ = ti_.Bind(registry_, this, seat_.Get()->GetProxy());
      if (!ime_bound_)
        log::w(kTag, "dmabuf present: text-input bind failed");
      else
        log::i(kTag, "dmabuf present: text-input-v3 bound (IME ready)");
    }
    // v4+ has per-format modifier feedback; v1–v3 use the legacy format list.
    if (feedback_.BoundVersion() >= 4)
      (void)feedback_.StartDefault(display_.Get());
    if (!wl::RoundtripWithTimeout(display_.Get()))
      return false;
    if (feedback_.BoundVersion() < 4)
      feedback_.CommitLegacy();

    mods_ = feedback_.Current().ModifiersFor(kDrmFormatArgb8888);
    // ACL_PRESENT_LINEAR_ONLY: act as if the compositor listed LINEAR alone,
    // as an embedded shell may. For testing that case on a compositor that
    // lists more; without LINEAR in the list it changes nothing.
    if (std::getenv("ACL_PRESENT_LINEAR_ONLY") != nullptr &&
        std::find(mods_.begin(), mods_.end(), std::uint64_t{0}) !=
            mods_.end()) {
      mods_.assign(1, std::uint64_t{0});
      log::i(kTag, "dmabuf present: ACL_PRESENT_LINEAR_ONLY, LINEAR alone");
    }
    log::i(kTag,
           "dmabuf present: compositor advertises {} modifier(s) for ARGB8888",
           mods_.size());

    // The wl_surface is shared by every shell; its role is established below
    // per ShellKind.
    if (!wl::SetupHandler(
            surface_, wl::construct<wl_surface_traits,
                                    wl_compositor_traits::Op::CreateSurface>(
                          *comp_.Get())))
      return false;
    setup_scale();
    fit_surface_scale();  // for GL mode, whose first buffer is Mesa's
    frame_.need = &need_frame_;
    frame_.count = &frame_callbacks_;
    frame_.deaf = &test_deaf_;

    if (!create_shell_role())
      return false;

    // Commit (no buffer) to elicit the initial configure, then present.
    surface_.Get()->Commit();
    (void)wl::RoundtripWithTimeout(display_.Get());
    // Shells without a size-bearing configure handshake (agl background and
    // fullscreen do not send one; ivi may) are ready for the first frame
    // immediately — the buffer is the requested/output size and the compositor
    // lays it out.
    if (!configured_ && shell_kind_ != ShellKind::Xdg) {
      configured_ = true;
      need_frame_ = true;
    }
    return true;
  }

  // ── Shell role creation (ACL_WL_SHELL dispatch)
  // ──────────────────────────────────────
  bool create_shell_role() noexcept {
    switch (shell_kind_) {
      case ShellKind::Xdg:
        return create_xdg_role();
      case ShellKind::Agl:
        if (create_agl_role())
          return true;
        log::w(kTag,
               "dmabuf present: agl_shell unavailable/refused; falling back to "
               "xdg");
        shell_kind_ = ShellKind::Xdg;
        return create_xdg_role();
      case ShellKind::Ivi:
        return create_ivi_role();
      case ShellKind::Simple:
        return create_simple_role();
    }
    return false;
  }

  // xdg-shell (desktop): xdg_surface + xdg_toplevel, titled; size/close via
  // configure.
  bool create_xdg_role() noexcept {
    if (xdg_wm_base_.IsNull()) {
      log::w(kTag, "dmabuf present: xdg_wm_base not bound");
      return false;
    }
    if (!wl::SetupHandler(xdg_surface_,
                          wl::construct<xdg_surface_traits,
                                        xdg_wm_base_traits::Op::GetXdgSurface>(
                              *xdg_wm_base_.Get(), surface_.Get()->GetProxy())))
      return false;
    xdg_surface_.Get()->app_ = this;
    if (!wl::SetupHandler(xdg_toplevel_,
                          wl::construct<xdg_toplevel_traits,
                                        xdg_surface_traits::Op::GetToplevel>(
                              *xdg_surface_.Get())))
      return false;
    xdg_toplevel_.Get()->suspended = &suspended_;
    xdg_toplevel_.Get()->need_frame = &need_frame_;
    xdg_toplevel_.Get()->closed = &closed_;
    xdg_toplevel_.Get()->asked_w = &asked_w_;
    xdg_toplevel_.Get()->asked_h = &asked_h_;
    xdg_toplevel_.Get()->bounds_w = &bounds_w_;
    xdg_toplevel_.Get()->bounds_h = &bounds_h_;
    xdg_toplevel_.Get()->fills = &fills_;
    // The size a4l opens at counts as taken, so a first configure that names
    // another one (a tile) is a resize like any later one.
    taken_w_ = w_;
    taken_h_ = h_;
    xdg_toplevel_.Get()->SetTitle(title_.c_str());
    xdg_toplevel_.Get()->SetAppId(app_id_.c_str());
    export_.run(registry_, surface_.Get()->GetProxy());
    follow_keep_screen_on();
    return true;
  }

  // AGL agl_shell: a4l is the shell client. Wait for the bound handshake, then
  // assign the surface the background (default) or a panel edge, and signal
  // ready. `Normal` presents a regular xdg surface and asks the compositor to
  // activate it (app_id-keyed).
  bool create_agl_role() noexcept {
    if (agl_.IsNull())
      return false;
    if (need_agl_bound_) {  // pump until bound_ok/bound_fail (agl_shell v2+)
      int ret = 0;
      while (ret >= 0 && !agl_.Get()->bound_done)
        ret = wl_display_dispatch(display_.Get());
      if (!agl_.Get()->bound_ok) {
        log::w(
            kTag,
            "dmabuf present: agl_shell bound_fail (extension already in use)");
        return false;
      }
    }
    if (agl_role_ == AglRole::Normal) {
      if (!create_xdg_role())
        return false;
      if (output_ != nullptr)
        agl_.Get()->ActivateApp(app_id_.c_str(), output_);
      return true;
    }
    if (output_ == nullptr) {
      log::w(kTag,
             "dmabuf present: agl_shell background/panel needs a wl_output");
      return false;
    }
    wl_proxy* surf = surface_.Get()->GetProxy();
    if (agl_role_ == AglRole::Background) {
      agl_.Get()->SetBackground(surf, output_);
    } else {
      const std::uint32_t edge =
          agl_role_ == AglRole::PanelTop
              ? static_cast<std::uint32_t>(agl::AglShellEdge::Top)
          : agl_role_ == AglRole::PanelBottom
              ? static_cast<std::uint32_t>(agl::AglShellEdge::Bottom)
          : agl_role_ == AglRole::PanelLeft
              ? static_cast<std::uint32_t>(agl::AglShellEdge::Left)
              : static_cast<std::uint32_t>(agl::AglShellEdge::Right);
      agl_.Get()->SetPanel(surf, output_, edge);
    }
    agl_.Get()->Ready();
    return true;
  }

  // ivi-shell: create the ivi_surface for the configured numeric id; the
  // compositor's ivi-controller maps the id to a layer/screen. configure(w,h)
  // arrives asynchronously.
  bool create_ivi_role() noexcept {
    if (ivi_app_.IsNull())
      return false;
    if (ivi_id_ == 0) {
      log::w(kTag,
             "dmabuf present: ivi-shell needs a surface id (--ivi-surface-id)");
      return false;
    }
    // surface_create(ivi_id, surface, new_id): the new object is the last
    // argument, so construct_at_end. construct() puts it first and
    // libwayland then reads the id as an object.
    if (!wl::SetupHandler(
            ivi_surface_,
            wl::construct_at_end<
                ivi::ivi_surface_traits,
                ivi::ivi_application_traits::Op::SurfaceCreate>(
                *ivi_app_.Get(), ivi_id_, surface_.Get()->GetProxy())))
      return false;
    ivi_surface_.Get()->configured = &configured_;
    ivi_surface_.Get()->need = &need_frame_;
    ivi_surface_.Get()->asked_w = &asked_w_;
    ivi_surface_.Get()->asked_h = &asked_h_;
    taken_w_ = w_;  // as create_xdg_role: a first size that differs is a resize
    taken_h_ = h_;
    log::i(kTag, "dmabuf present: ivi_surface id={}", ivi_id_);
    return true;
  }

  // zwp_fullscreen_shell_v1 ("simple"): present the surface fullscreen, no
  // window management. Default present method lets the compositor choose
  // scaling/centering.
  bool create_simple_role() noexcept {
    if (fsh_.IsNull())
      return false;
    fsh_.Get()->PresentSurface(
        surface_.Get()->GetProxy(),
        static_cast<std::uint32_t>(
            fsh::ZwpFullscreenShellV1PresentMethod::Default),
        output_);
    return true;
  }

  // Which shell global must the compositor advertise for the selected
  // ShellKind.
  bool shell_global_present() const noexcept {
    switch (shell_kind_) {
      case ShellKind::Xdg:
        return xdg_name_ != 0;
      case ShellKind::Agl:
        return agl_name_ != 0 || xdg_name_ != 0;  // agl falls back to xdg
      case ShellKind::Ivi:
        return ivi_name_ != 0;
      case ShellKind::Simple:
        return fsh_name_ != 0;
    }
    return false;
  }
  const char* shell_global_name() const noexcept {
    switch (shell_kind_) {
      case ShellKind::Xdg:
        return "xdg_wm_base";
      case ShellKind::Agl:
        return "agl_shell";
      case ShellKind::Ivi:
        return "ivi_application";
      case ShellKind::Simple:
        return "zwp_fullscreen_shell_v1";
    }
    return "?";
  }

  // wl::DmabufFeedback<Presenter> callbacks.
  void OnDmabufFeedback(const wl::FeedbackSnapshot&) noexcept {}
  void OnDmabufLegacyFormat(std::uint32_t, std::uint64_t) noexcept {}
  // wp_presentation feedback — the vsync clock that aligns Choreographer's
  // frameTimeNanos.
  void OnPresented(const wl::PresentFeedback& fb) noexcept {
    // An engine's own first picture is on screen: a4l submits none for it.
    if (mesa_attaches_ && !mesa_shown_) {
      mesa_shown_ = true;
      log::i(kTag, "the app's own first picture is on screen");
      shown_window().shown();
    }
    last_present_ns_ = to_monotonic_ns(
        fb.present_ns,
        presentation_.Bound() ? presentation_.clock() : CLOCK_MONOTONIC);
    if (fb.refresh_ns != 0)
      refresh_ns_ = fb.refresh_ns;
    last_flags_ = fb.flags;
    note_motion(fb.frame);
  }
  // ACL_FRAME_STATS: how even what the frames show moves (motion_stats.h).
  void note_motion(std::uint32_t frame) noexcept {
    Content& c = contents_[frame % contents_.size()];
    if (c.ns == 0 || c.frame != frame)
      return;
    const auto r =
        motion_.add(std::exchange(c.ns, 0), last_present_ns_, refresh_ns_);
    if (r)
      log::i(kTag,
             "motion-stats: {} steps shown, {:.1f} fps; after 1 refresh {}, 2 "
             "{}, more {}; uneven {}, standing still {}; off by p50 {:.1f}ms "
             "p90 {:.1f}ms; {:.1f}ms from frame time to screen",
             MotionStats::kSteps, r->fps, r->one, r->two, r->more, r->uneven,
             r->still, r->off_p50_ms, r->off_p90_ms, r->lag_ms);
  }
  void OnDiscarded(std::uint32_t) noexcept {}
  // xdg_surface handler dispatches configure here; the toplevel (ToplevelH)
  // drives suspended/close directly via the flag pointers wired in
  // create_xdg_role.
  void OnXdgSurfaceConfigure(std::uint32_t) noexcept {
    configured_ = true;
    need_frame_ = true;
  }

  // wl_pointer → app input (native side of a MotionEvent): left button = touch
  // Down/Up, motion while pressed = Move. Own the cursor: set it on enter (else
  // the compositor leaves it undefined over the window).
  void OnPointerEnter(const wl::PointerEvent& e) {
    px_ = e.x;
    py_ = e.y;
    pointer_enter_serial_ = e.serial;
    if (cursor_ready_ && pointer_.Get() != nullptr)
      cursor_.Set(pointer_.Get()->GetProxy(), pointer_enter_serial_, "default");
  }
  void OnPointerLeave() { cursor_.Reset(); }
  void OnPointerMotion(const wl::PointerEvent& e) {
    px_ = e.x;
    py_ = e.y;
    if (pointer_down_)
      deliver(PointerInput::Action::Move);
  }
  void OnPointerButton(const wl::PointerButtonEvent& e) {
    px_ = e.x;
    py_ = e.y;
    last_input_serial_ = e.serial;  // most recent input serial —
                                    // wl_data_device.set_selection needs one
    const bool pressed = e.state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (pressed == pointer_down_)
      return;  // only edges
    if (pressed && fingers_.active())
      return;  // the fingers have the pointer until they lift
    pointer_down_ = pressed;
    deliver(pressed ? PointerInput::Action::Down : PointerInput::Action::Up);
  }

  // wl_touch -> the same app input, with every finger (see TouchPointers). A
  // touchscreen with no mouse has no wl_pointer at all.
  // The time of the down, motion or up that is told of next (wcs, optional).
  void OnTouchTime(std::uint32_t ms) { touch_ms_ = ms; }
  void OnTouchDown(const wl::TouchPoint& p) {
    // Surface units to the app's pixels, as for the pointer.
    deliver(fingers_.frame());
    double x = 0, y = 0;
    input_point(p.x, p.y, &x, &y);
    deliver(fingers_.down(p.id, x, y, pointer_down_));
  }
  void OnTouchMotion(const wl::TouchPoint& p) {
    double x = 0, y = 0;
    input_point(p.x, p.y, &x, &y);
    moved_ms_ = touch_ms_;
    fingers_.motion(p.id, x, y);
  }
  void OnTouchFrame(wl::span<const wl::TouchPoint> /*points*/) {
    deliver(fingers_.frame());
  }
  void OnTouchUp(std::int32_t id) {
    deliver(fingers_.frame());
    deliver(fingers_.up(id));
  }
  void OnTouchCancel() { deliver(fingers_.cancel()); }

  // wl_keyboard → app input (native side of a KeyEvent). Press/release/repeat →
  // Down/Up.
  void OnKey(const wl::KeyEvent& e) {
    if (e.serial != 0)
      last_input_serial_ = e.serial;
    if (input_ == nullptr || !*input_)
      return;
    const bool pressed = e.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    const auto sym = static_cast<std::uint32_t>(e.keysym);
    const auto held =
        std::find_if(held_keys_.begin(), held_keys_.end(),
                     [&](const auto& k) { return k.first == e.key; });
    if (pressed && held == held_keys_.end())
      held_keys_.emplace_back(e.key, sym);
    else if (!pressed && held != held_keys_.end())
      held_keys_.erase(held);
    (*input_)(KeyInput{pressed ? KeyInput::Action::Down : KeyInput::Action::Up,
                       e.key, sym});
  }
  // Keyboard focus left the surface (wl::KeyboardHandler calls this). The
  // compositor sends no release for a key still down, and the next focus may
  // never see one: Alt held for the window switcher stayed "down" for the app,
  // and every key typed afterwards read as an Alt shortcut. Release what is
  // held, as Android cancels keys when a window loses focus.
  void OnKeyboardLeave() {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> held;
    held.swap(held_keys_);
    if (input_ == nullptr || !*input_)
      return;
    for (const auto& k : held)
      (*input_)(KeyInput{KeyInput::Action::Up, k.first, k.second});
  }
  // Keys down on this surface: (evdev keycode, keysym).
  std::vector<std::pair<std::uint32_t, std::uint32_t>> held_keys_;

  // wl::ime::TextInputListener — the compositor's IME (text-input-v3).
  // OnEnter: the surface just gained text-input focus and the facade re-issued
  // enable (if we asked to be active), which reset all state — so re-push it
  // and commit, or the IME stays inert.
  void OnEnter() override {
    // The facade re-issued enable() (if want_active_) before this callback,
    // which reset all state — so re-push it now that the text_input is enabled,
    // or the IME stays inert.
    ime_entered_ = true;
    log::i("acl.wm.dmabuf", "IME enter (surface focused){}",
           ime_visible_ ? " — pushing state" : "");
    if (ime_visible_) {
      ti_.ShowPanel();
      push_ime_state();
      while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
      }
    }
  }
  void OnLeave() override {
    ime_entered_ = false;
    if (std::exchange(ime_hide_held_, false))
      ti_.Deactivate();
    log::i("acl.wm.dmabuf", "IME leave (surface unfocused)");
  }
  void OnCommitString(std::string_view utf8) override {
    if (input_ != nullptr && *input_)
      (*input_)(TextInput{std::string(utf8), false, 1});
  }
  void OnPreeditString(std::string_view utf8,
                       std::int32_t,
                       std::int32_t) override {
    if (input_ != nullptr && *input_)
      (*input_)(TextInput{std::string(utf8), true, 1});
  }
  void OnDeleteSurroundingText(std::uint32_t before,
                               std::uint32_t after) override {
    if (input_ != nullptr && *input_)
      (*input_)(DeleteSurroundingText{before, after});
  }
  void OnKeysym(std::uint32_t,
                std::uint32_t,
                std::uint32_t,
                std::uint32_t) override {}

 private:
  void deliver(PointerInput::Action a) {
    if (input_ == nullptr || !*input_)
      return;
    double x = 0, y = 0;
    input_point(px_, py_, &x, &y);
    (*input_)(PointerInput{a, static_cast<float>(x), static_cast<float>(y)});
  }
  void deliver(std::optional<PointerInput> p) {
    if (!p || input_ == nullptr || !*input_)
      return;
    p->time_ms =
        p->action == PointerInput::Action::Move ? moved_ms_ : touch_ms_;
    (*input_)(*p);
  }
  std::uint32_t touch_ms_ = 0;  // the touch event being told of, 0: not known
  std::uint32_t moved_ms_ = 0;  // the last motion

  bool build_buffer(const gfx::DmabufFrame& frame) noexcept {
    wl_proxy* praw = feedback_.CreateParams();
    if (praw == nullptr) {
      log::w(kTag, "dmabuf present: create_params failed");
      return false;
    }
    params_.Attach(praw);
    // Each plane's dma-buf and its offset in it: one buffer shared by all of
    // them, or a buffer each. libwayland dups the fds.
    for (std::uint32_t i = 0; i < frame.plane_count; ++i) {
      params_.Get()->Add(
          frame.plane_fd(i), i, frame.planes[i].offset, frame.planes[i].stride,
          static_cast<std::uint32_t>(frame.modifier >> 32u),
          static_cast<std::uint32_t>(frame.modifier & 0xffffffffu));
    }
    wl_proxy* braw = wl::construct<
        wl_buffer_traits,
        dmabuf::zwp_linux_buffer_params_v1_traits::Op::CreateImmed>(
        *params_.Get(), static_cast<std::int32_t>(frame.width),
        static_cast<std::int32_t>(frame.height), frame.drm_format, 0u);
    if (braw == nullptr) {
      log::w(kTag, "dmabuf present: create_immed failed");
      return false;
    }
    buffer_._SetProxy(braw);
    buffer_.busy = &busy_;
    w_ = static_cast<int>(frame.width);
    h_ = static_cast<int>(frame.height);
    return true;
  }

  // The inode number of a dma-buf, which the kernel gives each buffer once;
  // two descriptors for one buffer agree on it. 0 if it cannot be read.
  static std::uint64_t dmabuf_identity(int fd) noexcept {
    struct stat st{};
    return fd >= 0 && ::fstat(fd, &st) == 0
               ? static_cast<std::uint64_t>(st.st_ino)
               : 0;
  }

  // Build the wl_buffer for ping-pong slot `s` from its (stable) dma-buf frame.
  // Each slot's wl_buffer.release clears its own busy flag.
  bool build_slot(int s, const gfx::DmabufFrame& frame) noexcept {
    wl_proxy* praw = feedback_.CreateParams();
    if (praw == nullptr) {
      log::w(kTag, "dmabuf present(loop): create_params failed");
      return false;
    }
    // A fresh, per-build params object (event-less for create_immed) —
    // destroyed at scope end. A shared member would trip WlPtr::Attach's
    // non-null assert on the second slot.
    wl::WlPtr<BufferParamsH> params;
    params.Attach(praw);
    for (std::uint32_t i = 0; i < frame.plane_count; ++i) {
      params.Get()->Add(
          frame.plane_fd(i), i, frame.planes[i].offset, frame.planes[i].stride,
          static_cast<std::uint32_t>(frame.modifier >> 32u),
          static_cast<std::uint32_t>(frame.modifier & 0xffffffffu));
    }
    wl_proxy* braw = wl::construct<
        wl_buffer_traits,
        dmabuf::zwp_linux_buffer_params_v1_traits::Op::CreateImmed>(
        *params.Get(), static_cast<std::int32_t>(frame.width),
        static_cast<std::int32_t>(frame.height), frame.drm_format, 0u);
    if (braw == nullptr) {
      log::w(kTag, "dmabuf present(loop): create_immed failed");
      return false;
    }
    slots_[s].handler._SetProxy(braw);
    slots_[s].handler.busy = &slots_[s].busy;
    slots_[s].built = true;
    w_ = static_cast<int>(frame.width);
    h_ = static_cast<int>(frame.height);
    return true;
  }

  int free_slot() const noexcept {
    for (int i = 0; i < kSlots; ++i)
      if (!slots_[i].busy)
        return i;
    return -1;
  }

  bool present_loop() noexcept {
    while (!closed_) {
      if (configured_ && (!suspended_ || ignore_suspend_) && need_frame_ &&
          (max_frames_ == 0 || frame_index_ < max_frames_)) {
        need_frame_ = false;
        // Request the next frame-callback tick, then attach + commit the frame.
        if (wl_proxy* raw =
                wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                    *surface_.Get()))
          frame_._SetProxy(raw);
        busy_ = true;
        surface_.Get()->Attach(buffer_.GetProxy(), 0, 0);
        damage_all();
        surface_.Get()->Commit();
        ++frame_index_;
      }
      if (max_frames_ != 0 && frame_index_ >= max_frames_ &&
          frame_callbacks_ >= max_frames_)
        break;
      while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
      }
      pollfd pfd{wl_display_get_fd(display_.Get()), POLLIN, 0};
      const int n = poll(&pfd, 1, 200);
      if (n < 0 && errno != EINTR)
        break;
      if (n > 0 && (pfd.revents & POLLIN)) {
        if (wl_display_dispatch(display_.Get()) < 0)
          break;
      } else if (n == 0) {
        wl_display_dispatch_pending(display_.Get());
      }
    }
    const bool clean =
        frame_index_ > 0 && (closed_ || frame_callbacks_ >= frame_index_);
    log::i(kTag, "dmabuf present: {} frame(s), {} callback(s); {} ({})",
           frame_index_, frame_callbacks_, closed_ ? "toplevel closed" : "done",
           clean ? "clean" : "aborted");
    return clean;
  }

  // Animated loop (S4b): each vsync tick (wl_surface.frame — the compositor is
  // ready for the next frame), pick a FREE ping-pong buffer (one the compositor
  // has released), render the next GPU frame into it via frame_fn_, and present
  // it. Double-buffered: the compositor holds one image while we render the
  // other, so the frame-callback/release cycle keeps flowing (a single buffer
  // would stall — the compositor holds it for scanout and won't release or
  // re-tick). end_frame fence-waits for the GPU copy before Commit.
  bool present_loop_dynamic() noexcept {
    while (!closed_) {
      if (configured_ && (!suspended_ || ignore_suspend_) && need_frame_ &&
          free_slot() >= 0 &&
          (max_frames_ == 0 || frame_index_ < max_frames_)) {
        const int s = free_slot();
        need_frame_ = false;
        gfx::DmabufFrame frame;
        if (!(*frame_fn_)(s, mods_, frame_time_ns(), frame_index_, &frame) ||
            frame.fd < 0)
          break;
        if (!slots_[s].built && !build_slot(s, frame))
          break;
        if (frame_index_ == 0)
          log::i(kTag,
                 "dmabuf present(loop): {}x{} {} modifier=0x{:x} {} plane(s), "
                 "{} buffers",
                 frame.width, frame.height,
                 frame.modifier_tiled ? "tiled" : "linear", frame.modifier,
                 frame.plane_count, kSlots);
        if (wl_proxy* raw =
                wl::construct<wl_callback_traits, wl_surface_traits::Op::Frame>(
                    *surface_.Get()))
          frame_._SetProxy(raw);
        slots_[s].busy = true;
        presentation_.Arm(
            surface_.Get()->GetProxy(),
            static_cast<std::uint32_t>(frame_index_));  // before commit
        surface_.Get()->Attach(slots_[s].handler.GetProxy(), 0, 0);
        damage_all();
        surface_.Get()->Commit();
        ++frame_index_;
      }
      if (max_frames_ != 0 && frame_index_ >= max_frames_ &&
          frame_callbacks_ >= max_frames_)
        break;
      while (wl_display_flush(display_.Get()) < 0 && errno == EAGAIN) {
      }
      presentation_.Reap();
      // Poll the wl fd + the wcs KeyboardHandler repeat timerfd (a held key
      // repeats).
      const int rfd = keyboard_.IsNull() ? -1 : keyboard_.Get()->GetRepeatFd();
      pollfd pfds[2] = {{wl_display_get_fd(display_.Get()), POLLIN, 0},
                        {rfd, POLLIN, 0}};
      const int n = poll(pfds, 2, kTickMs);
      if (n < 0 && errno != EINTR)
        break;
      if (n > 0 && (pfds[1].revents & POLLIN) != 0)
        keyboard_.Get()->DispatchRepeat();
      if (n > 0 && (pfds[0].revents & POLLIN)) {
        if (wl_display_dispatch(display_.Get()) < 0)
          break;
      } else if (n == 0) {
        // No frame callback within kTickMs — the compositor is throttling us
        // (the surface is occluded/unmapped, so wl_surface.frame legitimately
        // stops). Keep the animation progressing with a self-tick; when the
        // surface is visible, POLLIN wins first and we run at the compositor's
        // vsync cadence instead.
        wl_display_dispatch_pending(display_.Get());
        need_frame_ = true;
      }
    }
    presentation_.Release();
    ti_.Release();
    const bool clean =
        frame_index_ > 0 && (closed_ || frame_callbacks_ >= frame_index_);
    log::i(kTag, "dmabuf present(loop): {} frame(s), {} callback(s); {} ({})",
           frame_index_, frame_callbacks_, closed_ ? "toplevel closed" : "done",
           clean ? "clean" : "aborted");
    return clean;
  }

  // The vsync-aligned time for the frame about to be drawn
  // (Choreographer.frameTimeNanos): the last wp_presentation time plus one
  // refresh interval. CRITICAL: this is the Choreographer CLOCK, which must
  // advance continuously at the refresh rate even when the app is idle /
  // presents stall — it is present-driven only for grid ALIGNMENT. If it
  // stalls, a media renderer that schedules off vsync (ExoPlayer's
  // VideoFrameReleaseHelper) deadlocks: no new vsync -> no frame rendered -> no
  // present -> no new vsync. So if last_present+refresh has fallen into the
  // past, advance it by whole refresh intervals to the next grid point at or
  // after now.
  std::uint64_t frame_time_ns() const noexcept override {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const std::uint64_t now =
        static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull +
        static_cast<std::uint64_t>(ts.tv_nsec);
    if (last_present_ns_ == 0 || refresh_ns_ == 0)
      return now;
    // Snap to the most recent vsync grid point AT OR BEFORE now.
    // Choreographer.frameTimeNanos is the vsync that just occurred (the start
    // of the current frame period), never the next one — a future value makes
    // the framework's FrameDisplayEventReceiver clamp it to `now` and warn
    // ("Frame time is N ms in the future"), which jitters ExoPlayer's
    // VideoFrameReleaseHelper vsync sampling and wrecks its render-vs-drop
    // timing (every frame judged mistimed -> dropped). Still advances
    // continuously.
    std::uint64_t t = last_present_ns_;
    if (t > now)
      return now;  // presented after our own read — just use now
    t += ((now - t) / refresh_ns_) *
         refresh_ns_;  // floor to the grid point <= now
    return t;
  }

  void set_content_time(std::uint64_t ns) noexcept override {
    static const bool on = std::getenv("ACL_FRAME_STATS") != nullptr;
    content_ns_ = on ? ns : 0;
  }

  // Real wp_presentation feedback for the last committed frame — see
  // IPresenter. On CLOCK_MONOTONIC, as Chromium's base::TimeTicks is. Read on
  // the present thread (same as OnPresented).
  bool last_present_feedback(std::uint64_t* present_ns,
                             std::uint32_t* refresh_ns,
                             std::uint32_t* flags) const noexcept override {
    if (last_present_ns_ == 0)
      return false;  // nothing presented yet
    if (present_ns != nullptr)
      *present_ns = last_present_ns_;
    if (refresh_ns != nullptr)
      *refresh_ns = static_cast<std::uint32_t>(refresh_ns_);
    if (flags != nullptr)
      *flags = last_flags_;
    return true;
  }

  wl::DisplayHandle display_;
  wl::CRegistry registry_;
  wl::DmabufFeedback<Presenter> feedback_;
  wl::PresentationManager<Presenter>
      presentation_;  // wp_presentation (vsync clock)
  wl::WlPtr<SeatH> seat_;
  wl::WlPtr<wl::PointerHandler<Presenter>>
      pointer_;  // created on wl_seat capabilities
  wl::WlPtr<wl::KeyboardHandler<Presenter>>
      keyboard_;                   // created on wl_seat capabilities
  wl::ime::SelectedTextInput ti_;  // text-input-v3 (IME)
  wl::WlPtr<CompositorH> comp_;
  wl::WlPtr<SubcompositorH>
      subcomp_;  // wl_subcompositor (video HW-plane subsurface); optional
  wl::WlPtr<ViewporterH> viewporter_;  // wp_viewporter (scale the video plane
                                       // to View bounds); optional
  wl::WlPtr<ColorManagerH> color_manager_;  // wp_color_representation; optional
  wl::WlPtr<ShmH> shm_;                     // bound only for the cursor theme
  wl::CursorManager cursor_;                // wl_pointer.set_cursor on enter
  bool cursor_ready_ = false;
  std::uint32_t pointer_enter_serial_ = 0;
  std::uint32_t last_input_serial_ =
      0;  // most recent pointer-button/key serial (set_selection needs one)
  wl::WlPtr<DataDevMgrH> ddm_;          // wl_data_device_manager (clipboard)
  wl::WlPtr<DataDeviceH> data_device_;  // clipboard selection endpoint
  wl::WlPtr<DataSourceH> data_source_;  // current clipboard source (reused;
                                        // text stored in the handler)
  wl::WlPtr<wl::XdgWmBaseHandler> xdg_wm_base_;
  wl::WlPtr<SurfaceH> surface_;
  wl::WlPtr<wl::XdgSurfaceHandler<Presenter>> xdg_surface_;
  wl::WlPtr<ToplevelH> xdg_toplevel_;
  ToplevelExport export_;  // after the window: goes before it
  IdleInhibit idle_;       // the same
  static constexpr std::int32_t kMaxToplevelDim = 16384;
  std::int32_t asked_w_ = 0, asked_h_ = 0;  // the compositor's latest
  // The last video format turned away; read from the decode side.
  std::atomic<std::uint32_t> video_refused_format_{0};
  std::atomic<std::int64_t> video_shown_{0};  // frames committed to the plane
  // The size take_resize last reported; before that, the size opened at.
  std::int32_t taken_w_ = 0, taken_h_ = 0;
  bool fills_ = false;  // maximized or fullscreen, by the last configure
  bool fullscreen_asked_ = false;  // what the compositor was last asked
  const FullscreenMode fullscreen_mode_ = [] {
    const char* v = std::getenv("ACL_FULLSCREEN");
    const std::string_view s = v != nullptr ? v : "";
    return s == "off"   ? FullscreenMode::kNever
           : s == "app" ? FullscreenMode::kAlways
                        : FullscreenMode::kFilling;
  }();
  int rot_ = 0;  // the transform the picture is presented at
  // Alternate shells (ACL_WL_SHELL): only the selected one is bound. wl_output
  // targets the agl background/panel and the fullscreen present.
  wl::WlPtr<AglShellH> agl_;
  wl::WlPtr<IviAppH> ivi_app_;
  wl::WlPtr<IviSurfaceH> ivi_surface_;
  wl::WlPtr<FullscreenShellH> fsh_;
  wl_proxy* output_ = nullptr;  // first wl_output (event-less bare proxy)
  wl::WlPtr<BufferParamsH> params_;

  // Video HW-plane (wl_subsurface). present_video() enqueues a frame + geometry
  // from the DECODE thread; drain_video() consumes it on the Wayland thread.
  // video_pending_ borrows the frame's fd — the routing must keep it valid
  // until drained (or dup it); good enough for the first-piece single pending
  // slot (a newer frame supersedes an undrained one).
  SubsurfacePlane video_plane_;
  std::mutex video_mu_;
  gfx::DmabufFrame video_pending_{};
  bool video_has_pending_ = false;
  bool video_hide_req_ = false;
  bool video_on_top_req_ = false;  // asked for (set_video_on_top); video_mu_
  bool video_on_top_ = false;      // how the plane is stacked; Wayland thread
  int video_x_ = 0, video_y_ = 0, video_w_ = 0, video_h_ = 0;
  int vb_x_ = 0, vb_y_ = 0, vb_w_ = 0,
      vb_h_ = 0;  // video View on-screen bounds (set_video_bounds)
  bool vb_set_ = false;
  int oq_hx_ = -1, oq_hy_ = -1, oq_hw_ = -1,
      oq_hh_ = -1;               // last toplevel opaque-region hole (dedup)
  int oq_w_ = 0, oq_h_ = 0;      // the surface size that region was built for
  int geom_w_ = 0, geom_h_ = 0;  // the window geometry last set; 0: never
  // What the frame on the video plane was placed by: the app's rectangle and
  // the window's size, and the frame's picture: its size and where it starts
  // in the buffer.
  std::array<int, 6> placed_{};
  std::uint32_t placed_buf_w_ = 0, placed_buf_h_ = 0;
  std::uint32_t placed_crop_x_ = 0, placed_crop_y_ = 0;
  bool oq_dirty_ = false;  // opaque region set, awaiting a toplevel commit
  int video_wake_fd_ = ::eventfd(
      0,
      EFD_NONBLOCK | EFD_CLOEXEC);  // decode thread -> present loop wake
  PingThread ping_;                 // writes video_wake_fd_
  bool video_diag_ = std::getenv("ACL_VIDEO_DIAG") != nullptr;
  std::uint64_t video_enq_ = 0;
  BufferH buffer_;  // direct member: stable address for the dispatcher (static
                    // path)
  FrameH frame_;    // direct member: stable address for the dispatcher

  // ACL_FRAME_STATS: the frame time each frame in flight was drawn for.
  struct Content {
    std::uint32_t frame = 0;
    std::uint64_t ns = 0;
  };
  std::array<Content, 16> contents_{};
  std::uint64_t content_ns_ = 0;
  MotionStats motion_;

  // Ping-pong buffers for the animated loop. kSlots must match the producer's
  // dma-buf image count (gpu_dmabuf kBuffers). Each BufferH has a stable
  // address (array member). The deferred RenderThread pipeline needs a third
  // slot in transit or 2 starves; the fourth is for a compositor that holds a
  // replaced buffer for two refreshes (see gpu_dmabuf kBuffers). free_slot()
  // takes the lowest free one, so the fourth is built only if it is needed.
  static constexpr int kSlots = 4;
  struct Slot {
    BufferH handler;
    bool busy = false;
    bool built = false;
    std::uint64_t identity = 0;  // inode of the dma-buf `handler` wraps
  };
  Slot slots_[kSlots];
  int last_slot_ =
      -1;  // slot of the last submitted frame (re-attached by keepalive)
  bool external_ = false;  // frames come from the producer's swapchain
  // An app's own EGL window is on the toplevel (arm_present was called): a
  // resize is then the only time the surface's size can be said.
  bool mesa_attaches_ = false;
  bool mesa_shown_ = false;
  bool ext_armed_ = false;  // arm_external() asked; submit_external() pending
  // When keepalive() last asked for a tick on a commit with no buffer (see
  // stalled_wait_ns); 0 when none waits.
  std::uint64_t bufferless_tick_ns_ = 0;

  std::string title_, app_id_;
  std::vector<std::uint64_t>
      mods_;  // compositor's advertised XRGB8888 modifiers
  const DmabufFrameFn* frame_fn_ =
      nullptr;  // per-tick producer (animated loop)
  const InputCallback* input_ =
      nullptr;  // pointer/key/IME sink (loop borrows; A owns below)
  InputCallback
      owned_input_;  // owned input sink for the Looper-driven path (A)
  std::uint32_t comp_name_ = 0, comp_ver_ = 0, xdg_name_ = 0, xdg_ver_ = 0;
  std::uint32_t subcomp_name_ = 0,
                subcomp_ver_ = 0;  // wl_subcompositor (video plane)
  std::uint32_t vpr_name_ = 0,
                vpr_ver_ = 0;  // wp_viewporter (video plane scaling)
  std::uint32_t color_name_ = 0, color_ver_ = 0;  // wp_color_representation
  std::uint32_t shm_name_ = 0, shm_ver_ = 0;      // wl_shm (cursor theme only)
  std::uint32_t seat_name_ = 0, seat_ver_ = 0, ti_name_ = 0, ti_ver_ = 0;
  std::uint32_t ddm_name_ = 0,
                ddm_ver_ = 0;  // wl_data_device_manager (clipboard)
  std::uint32_t agl_name_ = 0, agl_ver_ = 0, ivi_name_ = 0, ivi_ver_ = 0;
  std::uint32_t fsh_name_ = 0, fsh_ver_ = 0, output_name_ = 0, output_ver_ = 0;
  ShellKind shell_kind_ = ShellKind::Xdg;   // ACL_WL_SHELL (default xdg)
  AglRole agl_role_ = AglRole::Background;  // ACL_AGL_WINDOW_TYPE
  std::uint32_t ivi_id_ = 0;                // ACL_IVI_SURFACE_ID
  bool need_agl_bound_ =
      false;  // await agl_shell bound_ok before set_background
  double px_ = 0.0, py_ = 0.0;
  bool pointer_down_ = false;
  wl::WlPtr<wl::TouchHandler<Presenter>> touch_;  // on wl_seat capabilities
  TouchPointers fingers_;                         // the fingers that are down
  std::uint32_t ime_type_ = 0;  // EditorInfo.inputType of the field
  std::int32_t ime_full_w_ = 0, ime_full_h_ = 0;
  bool ime_hide_held_ = false;  // hidden by the app, not yet disabled
  bool sizes_taken_ = false;    // the caller takes up the sizes asked for
  std::chrono::steady_clock::time_point ime_held_at_{};
  static constexpr std::chrono::milliseconds kImeHoldLimit{400};
  // The size take_resize last reported, in pixels, and the frames handed over
  // since (count_frame). Another thread may draw; it only counts.
  std::int32_t fit_w_ = 0, fit_h_ = 0;
  static constexpr std::uint32_t kFramesToFit = 4;  // the swapchain's depth
  std::atomic<std::uint32_t> frames_since_size_{kFramesToFit};
  bool want_ime_ = false, ime_bound_ = false, ime_visible_ = false,
       ime_entered_ = false;
  int w_ = 0, h_ = 0;  // in buffer pixels, the app's
  // The scale the window is drawn at, in 120ths (display_scale()): buffer
  // pixels for each unit of the surface's own coordinates. The compositor is
  // told the surface's size through surface_viewport_. 120: one, and no
  // viewport.
  int scale_120_ = 120;
  int wanted_120_ = 120;              // the same, were there no window_limit
  std::uint32_t comp_bound_ver_ = 0;  // wl_compositor, as bound
  wl::WlPtr<ViewportH> surface_viewport_;
  // The scale the compositor last said it wants, in 120ths; 0: not said.
  wl::WlPtr<FracScaleMgrH> frac_scale_mgr_;
  wl::WlPtr<FracScaleH> frac_scale_;
  int preferred_120_ = 0;
  std::uint32_t fsm_name_ = 0, fsm_ver_ = 0;
  int vp_w_ = 0, vp_h_ = 0;  // the destination last set; 0: never
  bool busy_ = false;
  std::uint64_t last_present_ns_ = 0,
                refresh_ns_ = 0;  // wp_presentation vsync clock
  std::uint32_t last_flags_ = 0;  // last WP_PRESENTATION_FEEDBACK_KIND_* flags
  std::uint64_t max_frames_ = 0, frame_index_ = 0, frame_callbacks_ = 0;
  bool configured_ = false, need_frame_ = false, closed_ = false;
  bool hidden_ = false;  // hide_window: unmapped, the app running on
  // The compositor's latest configure_bounds, in its units. 0: none sent.
  std::int32_t bounds_w_ = 0, bounds_h_ = 0;
  bool suspended_ = false;  // xdg_toplevel.suspended: surface occluded
                            // (locked/minimized) — pause present
  // Diagnostic override: keep presenting even while the compositor reports the
  // toplevel occluded, so a frame can be dumped (ACL_GPU_DUMP) for headless
  // validation when no display is actively viewing.
  const bool ignore_suspend_ = std::getenv("ACL_IGNORE_SUSPEND") != nullptr;
  // follow_plane's state: since when, and after how many of the toplevel's
  // callbacks, one has been awaited; whether the plane was asked, and how many
  // callbacks it had had by then.
  std::uint64_t overdue_since_ns_ = 0, overdue_count_ = 0, plane_count_ = 0;
  bool plane_asked_ = false, following_plane_ = false, said_following_ = false;
  // Diagnostic, ACL_WL_DROP_CALLBACKS: the toplevel's frame callbacks are
  // dropped while a plane is shown; with "all" the plane is not asked either,
  // as if the window were not on the screen. For the test of follow_plane.
  const char* const test_drop_callbacks_ = std::getenv("ACL_WL_DROP_CALLBACKS");
  bool test_deaf_ = false;
  // Diagnostic, ACL_WL_SECOND_READER: a thread that reads the connection on a
  // queue of its own, as a driver's swapchain does, so that this queue's
  // events are often read by someone else. For the test of that case.
  const bool second_reader_wanted_ =
      std::getenv("ACL_WL_SECOND_READER") != nullptr;
  std::thread second_reader_;
  std::atomic<bool> second_reader_stop_{false};
  void start_second_reader() noexcept {
    wl_display* const d = display_.Get();
    wl_event_queue* const q = wl_display_create_queue(d);
    if (q == nullptr)
      return;
    log::i(kTag, "ACL_WL_SECOND_READER: a second thread reads the connection");
    second_reader_ = std::thread([this, d, q] {
      while (!second_reader_stop_.load(std::memory_order_relaxed)) {
        while (wl_display_prepare_read_queue(d, q) != 0)
          wl_display_dispatch_queue_pending(d, q);
        pollfd pfd{wl_display_get_fd(d), POLLIN, 0};
        if (::poll(&pfd, 1, 20) > 0)
          wl_display_read_events(d);
        else
          wl_display_cancel_read(d);
      }
      wl_event_queue_destroy(q);
    });
  }
};

}  // namespace

bool present_dmabuf(const DmabufRenderFn& render,
                    std::string_view title,
                    std::string_view app_id,
                    int frames) noexcept {
  Presenter p;
  return p.run(render, title, app_id, frames);
}

bool present_dmabuf_loop(int /*width*/,
                         int /*height*/,
                         std::string_view title,
                         std::string_view app_id,
                         const DmabufFrameFn& render,
                         const InputCallback& input,
                         bool want_ime,
                         std::uint64_t max_frames) noexcept {
  Presenter p;
  return p.run_loop(render, input, want_ime, title, app_id, max_frames);
}

// The app's active presenter, for routing decoded video frames to its HW plane
// (see present.h).
namespace {
// Never destroyed: a decoder's thread may still ask while the process exits.
LiveStack<IPresenter>& video_presenters() {
  static auto* const s = new LiveStack<IPresenter>();
  return *s;
}
std::atomic<bool> g_video_plane_taken{false};
std::atomic<std::int64_t> g_video_plane_surface{0};
}  // namespace
LiveStack<IPresenter>::Ref active_video_presenter() {
  return video_presenters().newest();
}
void add_video_presenter(IPresenter* p) {
  video_presenters().add(p);
}
void remove_video_presenter(const IPresenter* p) {
  video_presenters().remove(p);
}
bool video_plane_taken() noexcept {
  return g_video_plane_taken.load(std::memory_order_acquire);
}
void set_video_plane_taken(bool taken) noexcept {
  g_video_plane_taken.store(taken, std::memory_order_release);
}
std::int64_t video_plane_surface() noexcept {
  return g_video_plane_surface.load(std::memory_order_acquire);
}
void set_video_plane_surface(std::int64_t handle) noexcept {
  g_video_plane_surface.store(handle, std::memory_order_release);
}
void clear_video_plane_surface(std::int64_t handle) noexcept {
  g_video_plane_surface.compare_exchange_strong(handle, 0,
                                                std::memory_order_acq_rel);
}

std::unique_ptr<IPresenter> presenter_open(int width,
                                           int height,
                                           std::string_view title,
                                           std::string_view app_id,
                                           InputCallback input,
                                           bool want_ime) noexcept {
  // A split child has no Wayland connection: its presenter is a proxy to the
  // broker, which opens the real one.
  if (split_child_active())
    return split_presenter_open(width, height, title, app_id, std::move(input),
                                want_ime);
  auto p = std::make_unique<Presenter>();
  if (!p->open(width, height, title, app_id, std::move(input), want_ime))
    return nullptr;
  return p;
}

}  // namespace acl::wm

#endif  // ACL_HAVE_WCS && ACL_HAVE_VULKAN
