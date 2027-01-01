// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l P2.4/V3 (docs/render-host-scope.md); native method contracts
// read from AOSP frameworks/base android.graphics
// {Bitmap,Canvas,BaseCanvas,Paint,ColorSpace} (Apache-2.0); Skia public core
// API. No GPL-3.0 sources.
//
// acl-owned minimal android.graphics JNI: thin natives over core Skia
// (SkBitmap/SkCanvas/ SkPaint), compiled with the DEVICE @CriticalNative
// convention (nativeIsImmutable / nSetColor take just the handle — no
// JNIEnv/jclass — matching the framework's @CriticalNative annotation that host
// ART honors). This is the ADR-4 "re-own android.graphics on our Skia" seam:
// real framework Bitmap/Canvas/Paint classes, a4l natives, Android's host
// libskia. Registered by a4l (register_acl_graphics) after dlopen; the Canvas's
// SkBitmap is later backed by a4l's dma-buf VkImage for GPU present (S3/S4).

#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <androidfw/Asset.h>  // android::Asset (ImageDecoder resource decode)
#include <androidfw/ResourceTypes.h>  // android::Res_png_9patch (nine-patch npTc chunk)
#include "GrDirectContext.h"
#include "SkBitmap.h"
#include "SkCanvas.h"
#include "SkClipOp.h"
#include "SkColor.h"
#include "SkColorFilter.h"
#include "SkColorMatrixFilter.h"  // MakeLightingFilter (LightingColorFilter)
#include "SkColorSpace.h"
#include "SkCornerPathEffect.h"
#include "SkDashPathEffect.h"
#include "SkData.h"
#include "SkDrawable.h"
#include "SkFont.h"
#include "SkFontMetrics.h"
#include "SkFontMgr.h"
#include "SkFontStyle.h"
#include "SkFontTypes.h"
#include "SkGradientShader.h"
#include "SkImage.h"
#include "SkImageFilter.h"
#include "SkImageInfo.h"
#include "SkJpegEncoder.h"  // Bitmap.compress -> JPEG
#include "SkMaskFilter.h"
#include "SkMatrix.h"
#include "SkPaint.h"
#include "SkPath.h"
#include "SkPathEffect.h"
#include "SkPathMeasure.h"
#include "SkPathOps.h"
#include "SkPathTypes.h"
#include "SkPicture.h"
#include "SkPictureRecorder.h"
#include "SkPixmap.h"
#include "SkPngChunkReader.h"
#include "SkPngEncoder.h"  // Bitmap.compress -> PNG
#include "SkPoint3.h"
#include "SkRRect.h"
#include "SkRect.h"
#include "SkRefCnt.h"
#include "SkRegion.h"
#include "SkRuntimeEffect.h"
#include "SkSamplingOptions.h"
#include "SkShader.h"
#include "SkShadowFlags.h"
#include "SkStream.h"
#include "SkTextBlob.h"
#include "SkTileMode.h"
#include "SkTypeface.h"
#include "SkWebpEncoder.h"  // Bitmap.compress -> WEBP
#include "camera_metadata.h"
#include "client_utils/android/BitmapRegionDecoder.h"
#include "codec/SkAndroidCodec.h"
#include "codec/SkCodec.h"
#include "effects/SkImageFilters.h"
#include "st_frame.h"
#include "utils/SkCamera.h"
#include "utils/SkNoDrawCanvas.h"
#include "utils/SkParsePath.h"
#include "utils/SkShadowUtils.h"
#include "utils/SkTextUtils.h"  // Paint.getTextPath

namespace {

struct AclFrame;  // a picture in a dma-buf; see draw_frame

// The Bitmap native handle: an SkBitmap + the mutability the framework tracks.
struct AclBitmap {
  SkBitmap bitmap;
  bool immutable = false;
  // Bitmap.wrapHardwareBuffer: the picture is this one, and `bitmap` has its
  // size and no pixels.
  std::shared_ptr<AclFrame> frame;
  // A mutable bitmap's last image (image_of): a copy of its pixels, and the
  // pixels' generation ID when copied.
  std::mutex image_mu;
  sk_sp<SkImage> image;
  std::uint32_t image_gen = 0;
};

// Draw `frame` into `dst`; `src` is the part of it that is drawn.
void draw_frame(SkCanvas* c,
                const std::shared_ptr<AclFrame>& frame,
                const SkRect& src,
                const SkRect& dst,
                const SkSamplingOptions& sampling,
                const SkPaint* paint);
// Copy `frame` out into `dst`. False where its memory cannot be read.
bool read_frame(const AclFrame& frame, const SkPixmap& dst);

// The Paint native handle. Android's Paint carries both draw state
// (color/style/stroke → SkPaint) AND text state (typeface/size → SkFont, which
// modern Skia split out of SkPaint).
struct AclPaint {
  SkPaint paint;
  SkFont font;
  int textAlign = 0;  // Paint.Align: LEFT=0, CENTER=1, RIGHT=2
  float letterSpacing =
      0;  // em; SkFont has no letter spacing, tracked for get/set parity
  // Paint flags with no SkPaint or SkFont state, kept as hwui's Paint keeps
  // them so that Paint.getFlags() gives them back. Only filterBitmap changes
  // what is drawn: a bitmap drawn with it is sampled linearly.
  bool filterBitmap = false;
  bool underline = false;
  bool strikeThru = false;
  bool devKern = false;
};

// ACL_FRAME_STATS: the images bitmap draws make, and how many of them copy the
// bitmap's pixels. Reset with each gfx-stats line.
std::atomic<std::uint64_t> g_bitmap_images{0};
std::atomic<std::uint64_t> g_bitmap_copies{0};
std::atomic<std::uint64_t> g_bitmap_copy_bytes{0};

// The image a bitmap draw records, counted.
//
// An immutable Bitmap (what BitmapFactory and ImageDecoder return, an
// immutable copy, one after Bitmap.setImmutable) has its SkBitmap marked
// immutable here, the first time it is drawn. Skia then shares its pixels
// instead of copying them into each image, and every image of it carries the
// pixels' ID, so the GPU texture made for the first is used by the rest across
// re-records, as hwui shares an immutable bitmap. Pixels written after all
// (Bitmap.copyPixelsFromBuffer does not check mutability, here as on Android)
// get a new ID when written, so later draws upload them again.
//
// A mutable bitmap is copied, as the app may write it while the render thread
// draws the frame; hwui shares it, uploading it while the UI thread waits,
// which a4l's render thread does not make the UI thread do. The copy is kept
// and given to later draws until the pixels' generation ID changes, so that a
// bitmap drawn unchanged frame after frame (an image loader's, decoded into a
// mutable bitmap) is copied once, and its GPU texture made once, instead of at
// every draw. Every write gives the pixels a new ID: Bitmap's setters and
// eraseColor (Skia's writePixels and eraseColor), copyPixelsFromBuffer,
// AndroidBitmap_unlockPixels (through setPixels), a Canvas drawing into the
// bitmap (Skia's raster draws take the pixels through accessPixels, which
// does it), and reconfigure (new pixels). The ID is read before the copy is
// made, so a write while copying leaves the copy with an older ID and the next
// draw copies again. A write from another thread in the middle of a draw into
// the bitmap can still be copied half done and kept until the next write, as
// hwui uploads it half done.
sk_sp<SkImage> image_of(AclBitmap& b) {
  if (b.immutable && !b.bitmap.isImmutable() && b.bitmap.getPixels() != nullptr)
    b.bitmap.setImmutable();
  g_bitmap_images.fetch_add(1, std::memory_order_relaxed);
  if (b.bitmap.isImmutable() || b.bitmap.getPixels() == nullptr)
    return SkImage::MakeFromBitmap(b.bitmap);
  const std::uint32_t gen = b.bitmap.getGenerationID();
  std::lock_guard<std::mutex> lock(b.image_mu);
  if (b.image != nullptr && b.image_gen == gen &&
      b.image->imageInfo() == b.bitmap.info())
    return b.image;
  g_bitmap_copies.fetch_add(1, std::memory_order_relaxed);
  g_bitmap_copy_bytes.fetch_add(b.bitmap.computeByteSize(),
                                std::memory_order_relaxed);
  b.image = SkImage::MakeFromBitmap(b.bitmap);
  b.image_gen = gen;
  return b.image;
}

// Drops a bitmap's kept image (image_of), when its pixels are freed or
// replaced.
void drop_image(AclBitmap& b) {
  std::lock_guard<std::mutex> lock(b.image_mu);
  b.image.reset();
}

// The sampling a bitmap drawn with `ap` gets: linear when the paint has
// FILTER_BITMAP_FLAG (Java's default paint does), nearest otherwise and with
// no paint, as hwui samples.
SkSamplingOptions bitmap_sampling(const AclPaint* ap) {
  return SkSamplingOptions(ap != nullptr && ap->filterBitmap
                               ? SkFilterMode::kLinear
                               : SkFilterMode::kNearest);
}

// RenderNode shim (ADR-4: hwui dropped, render stack re-owned). a4l renders via
// the GPU (Ganesh Vulkan → dma-buf), but immediate-mode: a Canvas over an
// SkSurface is NOT a RecordingCanvas, so the framework's View.draw() sees
// isHardwareAccelerated()==false and calls onDraw directly onto the (GPU or
// Bitmap) Canvas — hwui's RenderNode display-list recording is bypassed either
// way. So this only tracks the geometry/transform state the View reads back;
// recording/animation are no-ops. Lets the real android.view.View construct +
// measure/layout on host ART; the real present is the Vulkan Canvas
// (begin_frame). ── RenderNode display list (hwui's live-reference tree model,
// re-owned on Skia) ────────────── hwui records each RenderNode's content as a
// display list whose child references are LIVE pointers, and the RenderThread
// WALKS the tree every frame — a child's update is picked up with no parent
// re-record. a4l's earlier model recorded a node into ONE SkPicture, and
// drawRenderNode(child) became an SkDrawable that SkPictureRecorder SNAPSHOTS
// at finishRecording — so a parent cached a FROZEN copy of the child (the
// inversion that made settled TextureViews/Compose layers go stale and forced a
// re-record-everything hack). This restores hwui's model: a node's content is a
// SEQUENCE of segments (SkPictures of its own ops) split at child/texture-layer
// BOUNDARIES that the native walk (draw_rendernode_immediate) resolves LIVE at
// their position. SkPicture playback composes recorded setMatrix ops with the
// playback CTM, so splitting the recording preserves transforms across segment
// boundaries. Clean-room: hwui's semantics (SDK/AOSP-documented RenderNode
// model); no the predecessor.
struct AclRenderNode;    // self-reference in a child boundary
struct AclTextureLayer;  // TextureView layer boundary (defined with the
                         // SurfaceTexture natives)
struct DisplayItem {
  enum class Kind : std::uint8_t {
    Picture,
    Child,
    Layer,
    Functor,
    Hole
  } kind = Kind::Picture;
  sk_sp<SkPicture>
      picture;  // Picture: a segment of the node's own recorded ops
  sk_sp<AclRenderNode>
      child;  // Child: live reference to a child node (resolved at walk)
  AclTextureLayer* layer =
      nullptr;  // Layer: a TextureView's layer (Java-owned; not reffed here)
  int functor =
      -1;  // Functor: a WebView AwDrawFn functor id, drawn in-order at the walk
  SkMatrix matrix = SkMatrix::I();  // node-local CTM captured at the boundary
                                    // (Child/Layer/Functor)
  bool z_ordered = false;  // Child recorded inside an enableZ region: sort by Z
                           // + cast shadow
  // Child: a copy of the child made by freeze_subtree, not the live node. See
  // NodeContent::frozen_children.
  bool frozen = false;
  // The clip in force at the boundary, as its bounds in the node's own space
  // (Child/Layer/Functor). A ViewGroup that clips in drawChild or dispatchDraw
  // (clipToPadding, a sliding panel) does it with Canvas.clipRect before the
  // child is drawn; the walk applies this ahead of `matrix`.
  bool has_clip = false;
  SkRect clip = SkRect::MakeEmpty();
  // Hole: where a segment's picture punches a hole (Canvas.punchHole), in the
  // node's own space. The clear itself is in the picture; this is for the walk,
  // which has to know of the holes under a compositing layer.
  SkPath hole;
};

// What a node last recorded. A recording replaces it whole, and the
// RenderThread walks it while the UI thread records the next frame, so it is
// immutable once published: a reader takes a reference and keeps the snapshot
// it started with. (A vector replaced under a walk was a use-after-free, seen
// as a SIGSEGV in SkPicture playback on the RenderThread.)
struct NodeContent {
  // The segmented content: own-op SkPictures and live child/layer boundaries.
  std::vector<DisplayItem> items;
  // A single-picture fallback (deferred present-root path, leaf nodes with no
  // boundaries).
  sk_sp<SkPicture> picture;
  // Whether a child among the items is a frozen copy: the node was recorded
  // while every node was re-recorded each frame (force_record). Such a node is
  // out of date once that stops, and nIsValid says so. Android draws a view
  // that changed again without recording its parent again, and a parent
  // still holding its frozen copy kept drawing the view as it was: after a
  // translucent Activity closed, or the window was resized (the frames a4l
  // records whole), the screen stopped following any change below the top.
  bool frozen_children = false;
  // Whether this is a recording, which may hold nothing, or none was made.
  bool recorded = false;
};
// Guards only the pointer swap in AclRenderNode::content()/set_content().
inline std::mutex& node_content_mutex() {
  static std::mutex m;
  return m;
}

struct AclRenderNode : public SkRefCnt {
  int left = 0, top = 0, right = 0, bottom = 0;
  float alpha = 1.0f, cameraDistance = 0.0f;
  float translationX = 0, translationY = 0, translationZ = 0, elevation = 0;
  float rotation = 0, rotationX = 0, rotationY = 0;
  float scaleX = 1.0f, scaleY = 1.0f;
  float pivotX = 0, pivotY = 0;
  bool pivotExplicit = false;
  // hwui's LayerType: 0 none, 1 software (kept by the View, in Java), 2 a
  // compositing layer (RenderNode.setUseCompositingLayer, and
  // View.setLayerType(LAYER_TYPE_HARDWARE)). The walk draws a node of type 2
  // into an offscreen of its own and composites that with the layer's paint:
  // its alpha, blend mode and color filter, which is what hwui's
  // LayerProperties::setFromPaint takes of it.
  int layerType = 0;
  int layerAlpha = 255;
  SkBlendMode layerBlend = SkBlendMode::kSrcOver;
  // Set on the UI thread and read by the walk, which may be on another: a
  // reference is taken and replaced under the lock that guards the content.
  sk_sp<SkColorFilter> layer_color_filter() const {
    std::lock_guard<std::mutex> lk(node_content_mutex());
    return layer_color_filter_;
  }
  void set_layer_color_filter(sk_sp<SkColorFilter> filter) {
    std::lock_guard<std::mutex> lk(node_content_mutex());
    layer_color_filter_.swap(filter);
  }
  sk_sp<SkColorFilter> layer_color_filter_;
  // Shadow colors default to opaque BLACK (Android RenderNode default); the
  // walk multiplies them by the ambient/spot shadow alphas (0.039 / 0.19) when
  // casting an elevation shadow.
  int spotShadowColor = 0xFF000000, ambientShadowColor = 0xFF000000;
  bool clipToBounds = true, clipToOutline = false, allowForceDark = true;
  bool hasOverlappingRendering = true;
  // clipToOutline outline geometry (ViewOutlineProvider): a round-rect (radius
  // 0 == plain rect) or a convex path, in the node's local coords. Applied as a
  // clip by the walk when clipToOutline is set — the reason Material cards /
  // buttons / rounded images have rounded corners instead of squares.
  enum class OutlineKind : std::uint8_t {
    None,
    RoundRect,
    Path
  } outline_kind = OutlineKind::None;
  SkRect outline_rect = SkRect::MakeEmpty();
  float outline_radius = 0.0f;
  SkPath outline_path;
  // RenderNode.setRenderEffect (Compose Modifier.blur, backdrop blur): an
  // SkImageFilter the walk composites the node's content through (blur /
  // color-filter / offset / chain).
  sk_sp<SkImageFilter> render_effect;
  // RenderNode record/replay (Compose renders its content into RenderNode
  // layers): the recorded content, walked each frame by
  // draw_rendernode_immediate. Never null from content().
  std::shared_ptr<const NodeContent> content() const {
    static const std::shared_ptr<const NodeContent> empty =
        std::make_shared<NodeContent>();
    std::lock_guard<std::mutex> lk(node_content_mutex());
    return content_ ? content_ : empty;
  }
  void set_content(std::vector<DisplayItem> items, sk_sp<SkPicture> picture) {
    set_content(std::move(items), std::move(picture), true);
  }
  void discard_content() { set_content({}, nullptr, false); }
  void set_content(std::vector<DisplayItem> items,
                   sk_sp<SkPicture> picture,
                   bool recorded) {
    auto next = std::make_shared<NodeContent>();
    next->recorded = recorded;
    next->items = std::move(items);
    next->picture = std::move(picture);
    for (const DisplayItem& it : next->items)
      next->frozen_children = next->frozen_children || it.frozen;
    std::shared_ptr<const NodeContent> old = std::move(next);
    {
      std::lock_guard<std::mutex> lk(node_content_mutex());
      content_.swap(old);
    }
    // `old` (the previous content) is released here, outside the lock.
  }
  // Read and replaced only through content() and set_content().
  std::shared_ptr<const NodeContent> content_;
  // is_present_root marks a4l's top-level node whose RecordingCanvas draws
  // immediately onto the GPU SkCanvas (not recorded).
  bool is_present_root = false;
  // The name it was made with (a View's class name), kept under
  // ACL_IDLE_GATE_CHECK to say which views recorded again in a frame.
  std::string check_name;
  // Video SurfaceView hole-punch: when set, the walk clears this node's rect to
  // TRANSPARENT (kSrc) at the node's z-position — after the app's opaque
  // background, before the UI drawn on top — so the video wl_subsurface stacked
  // BELOW the (ARGB) toplevel shows through, with the UI compositing over the
  // rest. Set via acl_graphics_set_punch_hole for the app's video SurfaceView
  // RenderNode.
  bool punch_hole = false;
  // Under force_record, the present frame epoch this node last re-recorded in.
  // nIsValid reports the node invalid (forcing a re-record) only ONCE per frame
  // — the first time it is visited — then valid for the rest of that frame.
  // Without this, force_record reports invalid on EVERY visit, and because
  // immediate-mode drawing reaches a node via multiple paths, the subtree
  // re-records exponentially (measured 313k finishRecording / one frame). See
  // activity-transition-2s-force-record memory.
  std::uint64_t force_epoch = 0;
};

// Deep-copy a render-node subtree into an IMMUTABLE snapshot for the deferred
// RenderThread. The overlay pass force-records its decor every present,
// REPLACING the live node's display_list vector each frame; the RT walks the
// deferred snapshot one frame behind, so a Child holding a LIVE reference to
// that node races the replacement — a torn read where the RT sees frame N's
// vector or N+1's at random, which presents as the whole overlay
// pulsing/flickering. Freezing the subtree at record time (in boundary_child,
// ONLY under force_record) hands the RT its own copy: SkPictures are immutable
// (shared by ref), child nodes are copied recursively, so nothing the RT reads
// is mutated by the next re-record.
static sk_sp<AclRenderNode> freeze_subtree(AclRenderNode* n) {
  if (n == nullptr)
    return nullptr;
  auto c = sk_make_sp<AclRenderNode>();
  c->left = n->left;
  c->top = n->top;
  c->right = n->right;
  c->bottom = n->bottom;
  c->alpha = n->alpha;
  c->cameraDistance = n->cameraDistance;
  c->translationX = n->translationX;
  c->translationY = n->translationY;
  c->translationZ = n->translationZ;
  c->elevation = n->elevation;
  c->rotation = n->rotation;
  c->rotationX = n->rotationX;
  c->rotationY = n->rotationY;
  c->scaleX = n->scaleX;
  c->scaleY = n->scaleY;
  c->pivotX = n->pivotX;
  c->pivotY = n->pivotY;
  c->pivotExplicit = n->pivotExplicit;
  c->layerType = n->layerType;
  c->layerAlpha = n->layerAlpha;
  c->layerBlend = n->layerBlend;
  c->layer_color_filter_ = n->layer_color_filter();
  c->spotShadowColor = n->spotShadowColor;
  c->ambientShadowColor = n->ambientShadowColor;
  c->clipToBounds = n->clipToBounds;
  c->clipToOutline = n->clipToOutline;
  c->allowForceDark = n->allowForceDark;
  c->hasOverlappingRendering = n->hasOverlappingRendering;
  c->outline_kind = n->outline_kind;
  c->outline_rect = n->outline_rect;
  c->outline_radius = n->outline_radius;
  c->outline_path = n->outline_path;
  c->render_effect = n->render_effect;
  c->punch_hole = n->punch_hole;
  c->is_present_root = false;
  const std::shared_ptr<const NodeContent> src = n->content();
  std::vector<DisplayItem> copy;
  copy.reserve(src->items.size());
  for (const DisplayItem& it : src->items) {
    DisplayItem d;
    d.kind = it.kind;
    d.picture = it.picture;
    d.layer = it.layer;
    d.functor = it.functor;
    d.matrix = it.matrix;
    d.z_ordered = it.z_ordered;
    d.has_clip = it.has_clip;
    d.clip = it.clip;
    d.hole = it.hole;
    if (it.kind == DisplayItem::Kind::Child && it.child)
      d.child = freeze_subtree(
          it.child.get());  // recurse: no live child refs survive in the copy
    else
      d.child = it.child;
    copy.push_back(std::move(d));
  }
  // SkPicture is immutable — shared by ref, safe to read cross-thread.
  c->set_content(std::move(copy), src->picture);
  return c;
}

// ── Native handle guard ──────────────────────────────────────────────────────
// The framework stores every native object as a bare jlong in a Java field, so
// a native can be handed a pointer a4l never minted and has no way to tell from
// the value alone. Two ways that happens here, both observed as SIGSEGV:
//   * an ART boot image pre-initializes boot classes and bakes their static
//   state, including
//     native pointers minted inside dex2oat that mean nothing at run time
//     (Typeface_nativeGetStyle -> SkTypeface::fontStyle(), from a
//     preinitialized android.graphics.Typeface.<init>);
//   * a framework path a4l does not intercept constructs the Java object itself
//   and leaves a
//     stale or foreign long behind (android.graphics.fonts.Font.getStyle, fault
//     0x800000008).
// A null check does not catch either: the value is non-zero garbage. So a4l
// records every handle it mints and validates membership before dereferencing —
// an unrecognized handle degrades to a documented default instead of taking the
// process down.
//
// The count field mirrors the object's own ref count: typeface_ref() hands the
// SAME pointer back with an extra Skia ref, so two live Java Typefaces can
// share one address and the first free must not invalidate the handle the
// second still holds.
enum class HandleKind : std::uint8_t { kTypeface, kFont, kFontFamily };

class HandleTable {
 public:
  static void add(const void* p, HandleKind k) {
    if (p == nullptr)
      return;
    std::lock_guard<std::mutex> lock(mutex());
    Entry& e = map()[p];
    e.kind = k;
    ++e.count;
  }
  static void forget(const void* p) {
    if (p == nullptr)
      return;
    std::lock_guard<std::mutex> lock(mutex());
    auto it = map().find(p);
    if (it == map().end())
      return;
    if (--it->second.count <= 0)
      map().erase(it);
  }
  static bool holds(const void* p, HandleKind k) {
    if (p == nullptr)
      return false;
    std::lock_guard<std::mutex> lock(mutex());
    auto it = map().find(p);
    return it != map().end() && it->second.kind == k;
  }

 private:
  struct Entry {
    HandleKind kind = HandleKind::kTypeface;
    int count = 0;
  };
  static std::mutex& mutex() {
    static std::mutex m;
    return m;
  }
  static std::unordered_map<const void*, Entry>& map() {
    static std::unordered_map<const void*, Entry>* m =
        new std::unordered_map<const void*, Entry>();
    return *m;  // leaked deliberately: natives can run after static destructors
                // on teardown
  }
};

// Mint: register a freshly produced handle and return it as the jlong the
// framework stores.
template <class T>
jlong handle_mint(T* p, HandleKind k) {
  HandleTable::add(p, k);
  return reinterpret_cast<jlong>(p);
}

// Consume: nullptr unless this is a live handle a4l minted of exactly this
// kind. Set ACL_GRAPHICS_HANDLE_DEBUG=1 to see rejects — a silent default can
// otherwise hide a real gap (a framework path a4l should be intercepting but is
// not).
template <class T>
T* handle_checked(jlong h, HandleKind k, const char* who) {
  auto* p = reinterpret_cast<T*>(static_cast<std::uintptr_t>(h));
  if (HandleTable::holds(p, k))
    return p;
  if (h != 0) {
    static const bool debug = [] {
      const char* v = std::getenv("ACL_GRAPHICS_HANDLE_DEBUG");
      return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (debug)
      std::fprintf(stderr, "[acl.graphics] %s: rejected foreign handle %p\n",
                   who,
                   reinterpret_cast<void*>(static_cast<std::uintptr_t>(h)));
  }
  return nullptr;
}

// A shared default typeface for text, resolved once. The AOSP host Skia default
// SkFontMgr only exposes Skia's TEST fonts (ahem.ttf etc.), which lack real
// Latin glyphs, so load a real font file: ACL_GRAPHICS_FONT if set (point it at
// Android's Roboto-Regular.ttf), else a common host font, else fall back to the
// test typeface. Per-app font config (fonts.xml + the fallback chain) is future
// work.
sk_sp<SkTypeface> default_typeface() {
  static sk_sp<SkTypeface> tf = [] {
    const char* candidates[] = {
        std::getenv("ACL_GRAPHICS_FONT"),
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
    };
    for (const char* path : candidates) {
      if (path == nullptr || *path == '\0')
        continue;
      if (sk_sp<SkTypeface> t = SkTypeface::MakeFromFile(path))
        return t;
    }
    sk_sp<SkFontMgr> mgr = SkFontMgr::RefDefault();
    return mgr ? mgr->legacyMakeTypeface(nullptr, SkFontStyle::Normal())
               : sk_sp<SkTypeface>();
  }();
  return tf;
}

// Build an SkTypeface from a font file and hand back its raw handle (an
// SkTypeface*, +1 ref) as android.graphics.Typeface's native pointer —
// Typeface(long) wraps it, free_typeface() unrefs it. a4l calls this to seed
// distinct system families (sans/serif/monospace) from real font files: the
// framework's own path (Typeface.createFromFile / the @CriticalNative
// Font$Builder natives) is unavailable on this host. A dedicated,
// non-@CriticalNative entry avoids that ABI hazard.
extern "C" jlong acl_typeface_from_path(const char* path) {
  if (path == nullptr || *path == '\0')
    return 0;
  sk_sp<SkTypeface> tf = SkTypeface::MakeFromFile(path);
  if (!tf)
    return 0;
  return handle_mint(tf.release(), HandleKind::kTypeface);
}

// ── Font fallback ────────────────────────────────────────────────────────────
// A Paint draws with one typeface, and a character that typeface has no glyph
// for came out as its "missing glyph" box: the katakana middle dot an app
// puts between two words, in a UI font that is Latin only. Android looks the
// character up in the system's other fonts (minikin's fallback chain). Here
// text is cut into runs by font: the paint's, and for a character it has no
// glyph for, the first fallback font that has one. There is no shaping: a
// script that needs it gets its glyphs and not its ligatures or reordering.

// fontconfig, found at run time: it is the host's library, and the AOSP tree
// this file is built in has no headers for it. Only what a lookup needs,
// declared as fontconfig documents it (FcBool is int, FcChar32 unsigned int,
// FcChar8 unsigned char, FcResultMatch and FcMatchPattern are 0).
struct FontConfig {
  using Config = void;
  using Pattern = void;
  using CharSet = void;
  Config* (*init_load)() = nullptr;             // FcInitLoadConfigAndFonts
  Pattern* (*pattern_create)() = nullptr;       // FcPatternCreate
  void (*pattern_destroy)(Pattern*) = nullptr;  // FcPatternDestroy
  CharSet* (*charset_create)() = nullptr;       // FcCharSetCreate
  int (*charset_add)(CharSet*, unsigned int) = nullptr;  // FcCharSetAddChar
  void (*charset_destroy)(CharSet*) = nullptr;           // FcCharSetDestroy
  int (*add_charset)(Pattern*, const char*, const CharSet*) = nullptr;
  int (*add_string)(Pattern*, const char*, const unsigned char*) = nullptr;
  int (*substitute)(Config*, Pattern*, int) = nullptr;   // FcConfigSubstitute
  void (*default_substitute)(Pattern*) = nullptr;        // FcDefaultSubstitute
  Pattern* (*match)(Config*, Pattern*, int*) = nullptr;  // FcFontMatch
  int (*get_string)(const Pattern*,
                    const char*,
                    int,
                    unsigned char**) = nullptr;
  int (*get_integer)(const Pattern*, const char*, int, int*) = nullptr;
  Config* config = nullptr;

  // Load the library and the host's font configuration. False where there is
  // none. RTLD_DEEPBIND: fontconfig uses the host's FreeType and expat, and
  // must not be bound to the AOSP builds of them this library is linked to.
  bool load() {
    int flags = RTLD_NOW | RTLD_LOCAL;
#ifdef RTLD_DEEPBIND
    flags |= RTLD_DEEPBIND;
#endif
    void* lib = ::dlopen("libfontconfig.so.1", flags);
    if (lib == nullptr)
      return false;
    const auto sym = [lib](const char* name, auto* fn) {
      *fn = reinterpret_cast<std::remove_pointer_t<decltype(fn)>>(
          ::dlsym(lib, name));
      return *fn != nullptr;
    };
    if (!sym("FcInitLoadConfigAndFonts", &init_load) ||
        !sym("FcPatternCreate", &pattern_create) ||
        !sym("FcPatternDestroy", &pattern_destroy) ||
        !sym("FcCharSetCreate", &charset_create) ||
        !sym("FcCharSetAddChar", &charset_add) ||
        !sym("FcCharSetDestroy", &charset_destroy) ||
        !sym("FcPatternAddCharSet", &add_charset) ||
        !sym("FcPatternAddString", &add_string) ||
        !sym("FcConfigSubstitute", &substitute) ||
        !sym("FcDefaultSubstitute", &default_substitute) ||
        !sym("FcFontMatch", &match) ||
        !sym("FcPatternGetString", &get_string) ||
        !sym("FcPatternGetInteger", &get_integer))
      return false;
    config = init_load();
    return config != nullptr;
  }

  // The font file fontconfig likes best for `cp`, a sans-serif one where it
  // has the choice, and the face's index in it. It names a file whether or not
  // any font has the character; the caller looks.
  bool best_for(SkUnichar cp, std::string* file, int* index) const {
    Pattern* want = pattern_create();
    CharSet* chars = charset_create();
    if (want == nullptr || chars == nullptr) {
      if (want != nullptr)
        pattern_destroy(want);
      if (chars != nullptr)
        charset_destroy(chars);
      return false;
    }
    charset_add(chars, static_cast<unsigned int>(cp));
    add_charset(want, "charset", chars);
    add_string(want, "family",
               reinterpret_cast<const unsigned char*>("sans-serif"));
    substitute(config, want, 0);
    default_substitute(want);
    int result = 0;
    Pattern* found = match(config, want, &result);
    bool ok = false;
    if (found != nullptr) {
      unsigned char* path = nullptr;
      if (get_string(found, "file", 0, &path) == 0 && path != nullptr) {
        *file = reinterpret_cast<const char*>(path);
        *index = 0;
        get_integer(found, "index", 0, index);
        ok = true;
      }
      pattern_destroy(found);
    }
    charset_destroy(chars);
    pattern_destroy(want);
    return ok;
  }
};

// The fonts looked in for a character the paint's typeface has no glyph for:
// the files ACL_FONT_FALLBACK names (separated by colons), then whatever the
// host's fontconfig finds. A font is loaded when it is first needed and kept.
class FallbackFonts {
 public:
  static FallbackFonts& get() {
    static FallbackFonts* fonts = new FallbackFonts();  // never destroyed
    return *fonts;
  }

  // A typeface with a glyph for `cp`, or null.
  sk_sp<SkTypeface> find(SkUnichar cp) {
    std::lock_guard<std::mutex> lk(mu_);
    if (sk_sp<SkTypeface> have = loaded(cp))
      return have;
    if (missing_.count(cp) != 0)
      return nullptr;
    if (!named_) {
      named_ = true;
      if (const char* list = std::getenv("ACL_FONT_FALLBACK")) {
        const std::string all(list);
        for (std::size_t at = 0; at <= all.size();) {
          const std::size_t end = std::min(all.find(':', at), all.size());
          if (end > at)
            load(all.substr(at, end - at), 0);
          at = end + 1;
        }
        if (sk_sp<SkTypeface> have = loaded(cp))
          return have;
      }
    }
    if (!asked_host_) {
      asked_host_ = true;
      host_ok_ = host_.load();
    }
    std::string file;
    int index = 0;
    if (host_ok_ && host_.best_for(cp, &file, &index)) {
      load(file, index);
      if (sk_sp<SkTypeface> have = loaded(cp))
        return have;
    }
    // Not asked for again. Bounded: text can hold any number of characters
    // that no font has.
    if (missing_.size() >= kMaxMissing)
      missing_.clear();
    missing_.insert(cp);
    return nullptr;
  }

 private:
  static constexpr std::size_t kMaxMissing = 4096;
  static constexpr std::size_t kMaxFaces = 64;

  sk_sp<SkTypeface> loaded(SkUnichar cp) const {
    for (const sk_sp<SkTypeface>& face : faces_)
      if (face->unicharToGlyph(cp) != 0)
        return face;
    return nullptr;
  }

  void load(const std::string& file, int index) {
    const std::string key = file + '#' + std::to_string(index);
    if (faces_.size() >= kMaxFaces || !files_.insert(key).second)
      return;
    if (sk_sp<SkTypeface> face = SkTypeface::MakeFromFile(file.c_str(), index))
      faces_.push_back(std::move(face));
  }

  std::mutex mu_;
  std::vector<sk_sp<SkTypeface>> faces_;
  std::unordered_set<std::string> files_;  // tried, loaded or not
  std::unordered_set<SkUnichar> missing_;
  bool named_ = false, asked_host_ = false, host_ok_ = false;
  FontConfig host_;
};

// The code point of UTF-16 `text` at `*i`, which moves past it. Half a
// surrogate pair on its own is U+FFFD.
inline SkUnichar next_utf16(const jchar* text, int n, int* i) {
  const jchar a = text[(*i)++];
  if (a < 0xD800 || a > 0xDFFF)
    return a;
  if (a <= 0xDBFF && *i < n && text[*i] >= 0xDC00 && text[*i] <= 0xDFFF)
    return 0x10000 + ((static_cast<SkUnichar>(a) - 0xD800) << 10) +
           (text[(*i)++] - 0xDC00);
  return 0xFFFD;
}

// Calls run(font, start, count) for each stretch of text[0, n) that one font
// draws, in order: the paint's font, or a copy of it with a fallback typeface.
// ASCII is the paint's without a look.
template <class Run>
void for_each_font_run(const SkFont& font,
                       const jchar* text,
                       int n,
                       Run&& run) {
  int ascii = 0;
  while (ascii < n && text[ascii] < 0x80)
    ++ascii;
  if (ascii == n) {
    if (n > 0)
      run(font, 0, n);
    return;
  }
  const auto emit = [&](const sk_sp<SkTypeface>& face, int start, int count) {
    if (face == nullptr) {
      run(font, start, count);
      return;
    }
    SkFont other(font);
    other.setTypeface(face);
    run(other, start, count);
  };
  sk_sp<SkTypeface> face;  // of the run under way; null is the paint's own
  int start = 0;
  for (int i = 0; i < n;) {
    const int at = i;
    const SkUnichar cp = next_utf16(text, n, &i);
    sk_sp<SkTypeface> want;
    if (cp >= 0x80 && font.unicharToGlyph(cp) == 0)
      want = FallbackFonts::get().find(cp);
    if (want.get() != face.get()) {
      if (at > start)
        emit(face, start, at - start);
      face = std::move(want);
      start = at;
    }
  }
  emit(face, start, n - start);
}

// The advance of UTF-16 text[0, n), and its bounds from the pen's start if
// asked for, each run in its own font.
float measure_utf16(const AclPaint* ap,
                    const jchar* text,
                    int n,
                    SkRect* bounds = nullptr) {
  float total = 0;
  bool any = false;
  for_each_font_run(
      ap->font, text, n, [&](const SkFont& font, int start, int count) {
        SkRect b = SkRect::MakeEmpty();
        const float w =
            font.measureText(text + start, static_cast<std::size_t>(count) * 2,
                             SkTextEncoding::kUTF16,
                             bounds != nullptr ? &b : nullptr, &ap->paint);
        if (bounds != nullptr) {
          b.offset(total, 0);
          if (any)
            bounds->join(b);
          else
            *bounds = b;
          any = true;
        }
        total += w;
      });
  if (bounds != nullptr && !any)
    *bounds = SkRect::MakeEmpty();
  return total;
}

// The advance of each UTF-16 unit of text[0, n) into adv[0, n): a character's
// on its first unit, and none on the second half of a surrogate pair. Returns
// their sum.
float unit_advances(const AclPaint* ap, const jchar* text, int n, jfloat* adv) {
  float total = 0;
  for_each_font_run(
      ap->font, text, n, [&](const SkFont& font, int start, int count) {
        for (int i = start; i < start + count;) {
          const int at = i;
          next_utf16(text, start + count, &i);
          const float w =
              font.measureText(text + at, static_cast<std::size_t>(i - at) * 2,
                               SkTextEncoding::kUTF16, nullptr, &ap->paint);
          adv[at] = w;
          for (int k = at + 1; k < i; ++k)
            adv[k] = 0;
          total += w;
        }
      });
  return total;
}

// How far from x text[0, n) starts, by the paint's alignment.
float align_offset(const AclPaint* ap, const jchar* text, int n) {
  if (ap->textAlign == 0)
    return 0;
  const float w = measure_utf16(ap, text, n);
  return ap->textAlign == 1 ? -w / 2 : -w;
}

// The outline of UTF-16 text[0, n) with the pen at (x, y), as draw_utf16 would
// draw it. Glyphs with no outline (color emoji) add nothing.
SkPath path_of_utf16(const AclPaint* ap,
                     const jchar* text,
                     int n,
                     float x,
                     float y) {
  SkPath path;
  for_each_font_run(
      ap->font, text, n, [&](const SkFont& font, int start, int count) {
        const std::size_t bytes = static_cast<std::size_t>(count) * 2;
        SkPath run;
        SkTextUtils::GetPath(text + start, bytes, SkTextEncoding::kUTF16, x, y,
                             font, &run);
        path.addPath(run);
        if (start + count < n)
          x += font.measureText(text + start, bytes, SkTextEncoding::kUTF16,
                                nullptr, &ap->paint);
      });
  return path;
}

jclass g_bitmap_class = nullptr;  // global ref, for nativeCreate -> NewObject
jmethodID g_bitmap_ctor = nullptr;

// A GPU-surface-owned SkCanvas (from gpu_dmabuf.cpp's begin_frame) must not be
// deleted by the Java Canvas finalizer — the SkSurface owns it. Defined in
// gpu_dmabuf.cpp (same .so).
extern "C" bool acl_graphics_canvas_borrowed(void* c);
// A RenderNode recording canvas is owned by its SkPictureRecorder (see the
// RenderNode record/ replay block) — the Canvas finalizer must not delete it.
// Defined below.
bool is_recording_canvas(void* p);

// A software Canvas — Canvas(Bitmap) / Canvas() — can be retargeted to a new
// Bitmap via Canvas.setBitmap (AdaptiveIconDrawable composites into an
// offscreen Bitmap this way). A plain SkCanvas cannot rebind its target, so a
// raster canvas is a tiny wrapper holding a swappable SkCanvas, and its Java
// handle carries a low tag bit to distinguish it from the raw SkCanvas* handles
// the recording/GPU paths hand out (heap pointers are >=8-byte aligned, so bit
// 0 is free, and a tagged handle never collides with an untagged SkCanvas* used
// as a g_recorders key or as g_present_gpu_canvas). canvas_sk() resolves either
// kind with one bit test — no lock, no lookup on the draw path.
// A Picture's recording. The Picture and the Canvas it hands out for the
// recording both hold it, and either may be freed first. Its canvas is the
// recorder's while the recording is open and, once it has ended, one that
// draws nothing: a draw on that Canvas after Picture.endRecording is a draw on
// nothing rather than on memory the recorder has freed.
struct PictureRecording {
  SkPictureRecorder recorder;
  SkCanvas* open = nullptr;
  std::unique_ptr<SkCanvas> ended;
  SkCanvas* canvas() const { return open != nullptr ? open : ended.get(); }
};
struct AclRasterCanvas {
  std::unique_ptr<SkCanvas> sk;
  // Set for the Canvas a Picture hands out: draws go to its recording.
  std::shared_ptr<PictureRecording> picture;
};
constexpr jlong kRasterTag = 1;
// A RenderNode display-list recording canvas is a NodeRecorder (see the
// display-list model): its handle carries bit 1 so canvas_sk() resolves it to
// the CURRENT segment's SkCanvas, which changes each time the recording is
// split at a child/layer boundary while the Java-held handle stays stable. (bit
// 0 = raster wrapper, bit 1 = node recorder; heap pointers are >=8-byte aligned
// so both are free and never collide with a raw SkCanvas* handle.)
constexpr jlong kRecorderTag = 2;
inline bool is_raster_handle(jlong h) {
  return (h & kRasterTag) != 0;
}
inline bool is_recorder_handle(jlong h) {
  return (h & kRecorderTag) != 0;
}
inline AclRasterCanvas* raster_of(jlong h) {
  return reinterpret_cast<AclRasterCanvas*>(h & ~kRasterTag);
}
SkCanvas* recorder_seg_canvas(
    jlong h);  // current segment canvas; defined with NodeRecorder
// Keep a NodeRecorder's per-save-level CTM stack in sync with the app's
// save/restore calls, so a segment split inside a save scope can reconstruct
// each level's ORIGINAL restore-CTM (defined with NodeRecorder). No-ops for
// non-recorder handles.
void recorder_note_save(jlong h);
void recorder_note_restore(jlong h);
void recorder_note_restore_to(jlong h, int count);
inline SkCanvas* canvas_sk(jlong h) {
  if (h == 0)
    return nullptr;
  if (h & (kRasterTag | kRecorderTag)) {
    if (h & kRasterTag) {
      AclRasterCanvas* rc = raster_of(h);
      return rc->picture ? rc->picture->canvas() : rc->sk.get();
    }
    return recorder_seg_canvas(h);
  }
  return reinterpret_cast<SkCanvas*>(h);
}

// NativeAllocationRegistry finalizers (returned as function pointers to Java).
void free_bitmap(void* p) {
  delete reinterpret_cast<AclBitmap*>(p);
}
void free_paint(void* p) {
  delete reinterpret_cast<AclPaint*>(p);
}
void free_node_recorder(jlong h);  // defined with NodeRecorder
void free_canvas(void* p) {
  const jlong h = reinterpret_cast<jlong>(p);
  if (is_raster_handle(h)) {
    delete raster_of(h);
    return;
  }  // our wrapper owns its SkCanvas
  if (is_recorder_handle(h)) {
    free_node_recorder(h);
    return;
  }  // our NodeRecorder owns its segments
  if (acl_graphics_canvas_borrowed(p))
    return;  // surface-owned (GPU); not ours to delete
  if (is_recording_canvas(p))
    return;  // owned by its SkPictureRecorder; not ours
  delete reinterpret_cast<SkCanvas*>(p);
}
void free_path(void* p) {
  delete reinterpret_cast<SkPath*>(p);
}
void free_matrix(void* p) {
  delete reinterpret_cast<SkMatrix*>(p);
}
void free_shader(void* p) {
  SkSafeUnref(reinterpret_cast<SkShader*>(p));
}
// Release Compose's ownership ref. The node survives past this if a parent's
// recorded picture still references it via an AclRenderNodeDrawable
// (resolve-at-replay), and is freed when the last ref drops.
void free_rendernode(void* p) {
  SkSafeUnref(reinterpret_cast<AclRenderNode*>(p));
}
void free_colorspace(void* p) {
  SkSafeUnref(reinterpret_cast<SkColorSpace*>(p));
}

// android.graphics.Bitmap.Config.nativeInt -> SkColorType (ARGB_8888 == 5).
SkColorType config_to_ct(jint cfg) {
  switch (cfg) {
    case 1:
      return kAlpha_8_SkColorType;
    case 3:
      return kRGB_565_SkColorType;
    case 5:
      return kN32_SkColorType;  // ARGB_8888
    default:
      return kN32_SkColorType;
  }
}

// ── Bitmap
// ────────────────────────────────────────────────────────────────────
jobject Bitmap_nativeCreate(JNIEnv* env,
                            jclass,
                            jintArray /*colors*/,
                            jint /*offset*/,
                            jint /*stride*/,
                            jint width,
                            jint height,
                            jint config,
                            jboolean isMutable,
                            jlong colorSpacePtr) {
  auto* w = new AclBitmap();
  auto* cs = reinterpret_cast<SkColorSpace*>(colorSpacePtr);
  const SkImageInfo info = SkImageInfo::Make(
      width, height, config_to_ct(config), kPremul_SkAlphaType,
      cs ? sk_ref_sp(cs) : SkColorSpace::MakeSRGB());
  if (!w->bitmap.tryAllocPixels(info)) {
    delete w;
    return nullptr;
  }
  w->bitmap.eraseColor(SK_ColorTRANSPARENT);
  w->immutable = (isMutable == JNI_FALSE);
  return env->NewObject(g_bitmap_class, g_bitmap_ctor,
                        reinterpret_cast<jlong>(w), width, height,
                        /*density=*/0, /*requestPremultiplied=*/JNI_TRUE,
                        /*ninePatchChunk=*/static_cast<jbyteArray>(nullptr),
                        /*ninePatchInsets=*/static_cast<jobject>(nullptr));
}

jlong Bitmap_nativeGetNativeFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_bitmap);
}

jint Bitmap_nativeGetPixel(JNIEnv*, jclass, jlong ptr, jint x, jint y) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return static_cast<jint>(w->bitmap.getColor(x, y));
}

// Bitmap.getPixels: read a w×h region at (x,y) into the int[] as
// unpremultiplied ARGB Color ints, at `offset` with `stride` ints per row. kN32
// (BGRA on LE) unpremul packs as 0xAARRGGBB == the Android Color int. Used e.g.
// to read a downloaded icon's pixels when building a notification.
void Bitmap_nativeGetPixels(JNIEnv* env,
                            jclass,
                            jlong ptr,
                            jintArray pixels,
                            jint offset,
                            jint stride,
                            jint x,
                            jint y,
                            jint width,
                            jint height) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr || pixels == nullptr || width <= 0 || height <= 0)
    return;
  jint* dst = env->GetIntArrayElements(pixels, nullptr);
  if (dst == nullptr)
    return;
  const SkImageInfo info =
      SkImageInfo::Make(width, height, kN32_SkColorType, kUnpremul_SkAlphaType);
  w->bitmap.readPixels(info, dst + offset,
                       static_cast<size_t>(stride) * sizeof(jint), x, y);
  env->ReleaseIntArrayElements(pixels, dst, 0);  // copy back + release
}

// Bitmap.setPixels -> write an int[] of unpremultiplied Color ints into the
// bitmap (converting to its config/alpha). Mirror of nativeGetPixels; needed by
// the NDK AndroidBitmap_unlockPixels copy- back (a native lib that locks a
// Bitmap, mutates the pixels, and unlocks — e.g. Telegram's stack blur). No-op
// on an immutable bitmap.
void Bitmap_nativeSetPixels(JNIEnv* env,
                            jclass,
                            jlong ptr,
                            jintArray pixels,
                            jint offset,
                            jint stride,
                            jint x,
                            jint y,
                            jint width,
                            jint height) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr || w->immutable || pixels == nullptr || width <= 0 ||
      height <= 0)
    return;
  jint* src = env->GetIntArrayElements(pixels, nullptr);
  if (src == nullptr)
    return;
  const SkImageInfo info =
      SkImageInfo::Make(width, height, kN32_SkColorType, kUnpremul_SkAlphaType);
  const SkPixmap pm(info, src + offset,
                    static_cast<size_t>(stride) * sizeof(jint));
  w->bitmap.writePixels(pm, x, y);
  env->ReleaseIntArrayElements(
      pixels, src, JNI_ABORT);  // src read-only; nothing to copy back
}

// The memory behind a java.nio.Buffer from its position on, for
// Bitmap.copyPixelsToBuffer and copyPixelsFromBuffer, which take a ByteBuffer,
// ShortBuffer or IntBuffer that is direct or backed by an array. For an array
// the elements are pinned until the destructor; `write` says whether they were
// changed.
class BufferBytes {
 public:
  BufferBytes(JNIEnv* env, jobject buffer, bool write)
      : env_(env), write_(write) {
    if (buffer == nullptr)
      return;
    jclass cls = env->FindClass("java/nio/Buffer");
    if (cls == nullptr)
      return;
    const jmethodID position = env->GetMethodID(cls, "position", "()I");
    const jmethodID limit = env->GetMethodID(cls, "limit", "()I");
    const jmethodID has_array = env->GetMethodID(cls, "hasArray", "()Z");
    const jmethodID array =
        env->GetMethodID(cls, "array", "()Ljava/lang/Object;");
    const jmethodID array_offset = env->GetMethodID(cls, "arrayOffset", "()I");
    env->DeleteLocalRef(cls);
    if (position == nullptr || limit == nullptr || has_array == nullptr ||
        array == nullptr || array_offset == nullptr)
      return;
    size_t element = 1;
    if (is_a(buffer, "java/nio/ShortBuffer"))
      element = 2;
    else if (is_a(buffer, "java/nio/IntBuffer"))
      element = 4;
    const jint pos = env->CallIntMethod(buffer, position);
    const jint lim = env->CallIntMethod(buffer, limit);
    if (env->ExceptionCheck() || pos < 0 || lim < pos)
      return;
    size_ = static_cast<size_t>(lim - pos) * element;
    if (void* direct = env->GetDirectBufferAddress(buffer)) {
      bytes_ =
          static_cast<uint8_t*>(direct) + static_cast<size_t>(pos) * element;
      return;
    }
    if (env->CallBooleanMethod(buffer, has_array) != JNI_TRUE ||
        env->ExceptionCheck())
      return;
    array_ = static_cast<jarray>(env->CallObjectMethod(buffer, array));
    const jint offset = env->CallIntMethod(buffer, array_offset);
    if (env->ExceptionCheck() || array_ == nullptr || offset < 0)
      return;
    pinned_ = env->GetPrimitiveArrayCritical(array_, nullptr);
    if (pinned_ != nullptr)
      bytes_ =
          static_cast<uint8_t*>(pinned_) +
          (static_cast<size_t>(offset) + static_cast<size_t>(pos)) * element;
  }
  ~BufferBytes() {
    if (pinned_ != nullptr)
      env_->ReleasePrimitiveArrayCritical(array_, pinned_,
                                          write_ ? 0 : JNI_ABORT);
    if (array_ != nullptr)
      env_->DeleteLocalRef(array_);
  }
  BufferBytes(const BufferBytes&) = delete;
  BufferBytes& operator=(const BufferBytes&) = delete;

  uint8_t* bytes() const { return bytes_; }  // null if the buffer has no memory
  size_t size() const { return size_; }      // from the position to the limit

 private:
  bool is_a(jobject o, const char* name) {
    jclass c = env_->FindClass(name);
    if (c == nullptr) {
      env_->ExceptionClear();
      return false;
    }
    const bool yes = env_->IsInstanceOf(o, c) == JNI_TRUE;
    env_->DeleteLocalRef(c);
    return yes;
  }
  JNIEnv* env_;
  bool write_;
  jarray array_ = nullptr;
  void* pinned_ = nullptr;
  uint8_t* bytes_ = nullptr;
  size_t size_ = 0;
};

// How a bitmap's pixels lie in a buffer an app copies them to or from: as the
// bitmap has them, except that Android's ARGB_8888 is R, G, B, A in memory and
// a4l keeps such a bitmap as kN32 (B, G, R, A here).
SkImageInfo buffer_info(const SkBitmap& bm) {
  return bm.colorType() == kBGRA_8888_SkColorType
             ? bm.info().makeColorType(kRGBA_8888_SkColorType)
             : bm.info();
}

// Bitmap.copyPixelsToBuffer: the bitmap's rows, getRowBytes() apart, into the
// buffer at its position. Bitmap has checked that they fit and moves the
// position afterwards; the size is checked again here because this writes
// memory.
void Bitmap_nativeCopyPixelsToBuffer(JNIEnv* env,
                                     jclass,
                                     jlong ptr,
                                     jobject dst) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr || w->bitmap.getPixels() == nullptr)
    return;
  const BufferBytes out(env, dst, true);
  if (out.bytes() == nullptr || out.size() < w->bitmap.computeByteSize())
    return;
  w->bitmap.readPixels(buffer_info(w->bitmap), out.bytes(),
                       w->bitmap.rowBytes(), 0, 0);
}

// Bitmap.copyPixelsFromBuffer: the reverse. An app that decodes or receives an
// image itself fills its Bitmap this way.
void Bitmap_nativeCopyPixelsFromBuffer(JNIEnv* env,
                                       jclass,
                                       jlong ptr,
                                       jobject src) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr || w->bitmap.getPixels() == nullptr)
    return;
  const BufferBytes in(env, src, false);
  if (in.bytes() == nullptr || in.size() < w->bitmap.computeByteSize())
    return;
  w->bitmap.writePixels(
      SkPixmap(buffer_info(w->bitmap), in.bytes(), w->bitmap.rowBytes()), 0, 0);
  w->bitmap.notifyPixelsChanged();
}

// Bitmap.setPixel: one unpremultiplied Color int, converted to the bitmap's
// config and alpha as nativeSetPixels does. Bitmap.setPixel has checked the
// bounds; an immutable bitmap is left alone here as there.
void Bitmap_nativeSetPixel(JNIEnv*,
                           jclass,
                           jlong ptr,
                           jint x,
                           jint y,
                           jint color) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr || w->immutable)
    return;
  const SkImageInfo info =
      SkImageInfo::Make(1, 1, kN32_SkColorType, kUnpremul_SkAlphaType);
  const SkPixmap pm(info, &color, sizeof(jint));
  w->bitmap.writePixels(pm, x, y);
}

jint Bitmap_nativeGetAllocationByteCount(JNIEnv*, jclass, jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return static_cast<jint>(w->bitmap.computeByteSize());
}

void Bitmap_nativeSetHasAlpha(JNIEnv*,
                              jclass,
                              jlong ptr,
                              jboolean hasAlpha,
                              jboolean premul) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr)
    return;
  const SkAlphaType at =
      (hasAlpha == JNI_FALSE)
          ? kOpaque_SkAlphaType
          : (premul != JNI_FALSE ? kPremul_SkAlphaType : kUnpremul_SkAlphaType);
  w->bitmap.setAlphaType(at);
}

void Bitmap_nativeErase(JNIEnv*, jclass, jlong ptr, jint color) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w != nullptr && !w->immutable)  // Bitmap.eraseColor refuses as well
    w->bitmap.eraseColor(static_cast<SkColor>(color));
}

// Bitmap.copy(Config, isMutable) -> nativeCopy: allocate a new SkBitmap in the
// requested Config and convert-copy the source pixels into it. Skia's
// readPixels does the color-type / alpha / color- space conversion (e.g.
// ARGB_8888 -> RGB_565 or -> ALPHA_8); the common case is a same-config deep
// copy for a mutable working buffer. density + premultiplied are re-applied by
// Bitmap.copy() in Java on the returned object, so density=0 here matches
// nativeCreate. Bitmap.nativeComputeColorSpace(nativeBitmap) ->
// android.graphics.ColorSpace. a4l's bitmaps are sRGB; return
// ColorSpace.get(ColorSpace.Named.SRGB) rather than reconstructing one from the
// SkColorSpace. Telegram computes this on its theme-loading thread; the missing
// native killed that thread and stalled the UI. Returns null on any resolution
// failure (Bitmap.getColorSpace tolerates a null from a recycled/odd bitmap).
jobject Bitmap_nativeComputeColorSpace(JNIEnv* env,
                                       jclass,
                                       jlong /*bitmapHandle*/) {
  jclass csCls = env->FindClass("android/graphics/ColorSpace");
  jclass namedCls = env->FindClass("android/graphics/ColorSpace$Named");
  if (csCls == nullptr || namedCls == nullptr) {
    env->ExceptionClear();
    return nullptr;
  }
  jfieldID srgbF = env->GetStaticFieldID(namedCls, "SRGB",
                                         "Landroid/graphics/ColorSpace$Named;");
  jmethodID getM = env->GetStaticMethodID(
      csCls, "get",
      "(Landroid/graphics/ColorSpace$Named;)Landroid/graphics/ColorSpace;");
  if (srgbF == nullptr || getM == nullptr) {
    env->ExceptionClear();
    return nullptr;
  }
  jobject srgb = env->GetStaticObjectField(namedCls, srgbF);
  jobject result = env->CallStaticObjectMethod(csCls, getM, srgb);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return result;
}
// A deep copy of `src` in color type `ct`, shared by Bitmap.copy and the
// ashmem copies.
jobject copy_bitmap(JNIEnv* env,
                    const AclBitmap* src,
                    SkColorType ct,
                    bool is_mutable) {
  if (src == nullptr)
    return nullptr;
  const int width = src->bitmap.width();
  const int height = src->bitmap.height();
  // Coerce the alpha type to one the destination color type allows (565 is
  // always opaque; a single-channel ALPHA_8 can't be opaque) — otherwise
  // SkImageInfo/tryAllocPixels rejects it.
  SkAlphaType at = src->bitmap.alphaType();
  if (ct == kRGB_565_SkColorType)
    at = kOpaque_SkAlphaType;
  else if (ct == kAlpha_8_SkColorType && at == kOpaque_SkAlphaType)
    at = kPremul_SkAlphaType;
  auto* w = new AclBitmap();
  sk_sp<SkColorSpace> cs = src->bitmap.refColorSpace();
  const SkImageInfo info = SkImageInfo::Make(
      width, height, ct, at, cs ? cs : SkColorSpace::MakeSRGB());
  if (!w->bitmap.tryAllocPixels(info)) {
    delete w;
    return nullptr;
  }
  if (!(src->frame ? read_frame(*src->frame, w->bitmap.pixmap())
                   : src->bitmap.readPixels(w->bitmap.pixmap(), 0, 0)))
    w->bitmap.eraseColor(SK_ColorTRANSPARENT);  // unsupported conversion ->
                                                // transparent, not a crash
  w->immutable = !is_mutable;
  return env->NewObject(g_bitmap_class, g_bitmap_ctor,
                        reinterpret_cast<jlong>(w), width, height,
                        /*density=*/0, /*requestPremultiplied=*/JNI_TRUE,
                        /*ninePatchChunk=*/static_cast<jbyteArray>(nullptr),
                        /*ninePatchInsets=*/static_cast<jobject>(nullptr));
}
jobject Bitmap_nativeCopy(JNIEnv* env,
                          jclass,
                          jlong srcPtr,
                          jint dstConfig,
                          jboolean isMutable) {
  return copy_bitmap(env, reinterpret_cast<AclBitmap*>(srcPtr),
                     config_to_ct(dstConfig), isMutable != JNI_FALSE);
}
// Bitmap.extractAlpha: a new ALPHA_8 bitmap of the source's alpha. A paint
// with a mask filter (a blur, for a shadow or glow) gives the filtered alpha,
// which may be larger than the source; offsetXY then says where its origin
// sits relative to the source's. Null if the pixels cannot be had, which
// Bitmap.extractAlpha turns into a RuntimeException.
jobject Bitmap_nativeExtractAlpha(JNIEnv* env,
                                  jclass,
                                  jlong srcPtr,
                                  jlong paintPtr,
                                  jintArray offsetXY) {
  const auto* src = reinterpret_cast<AclBitmap*>(srcPtr);
  if (src == nullptr)
    return nullptr;
  const auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  auto w = std::make_unique<AclBitmap>();
  SkIPoint offset = SkIPoint::Make(0, 0);
  if (!src->bitmap.extractAlpha(
          &w->bitmap, ap != nullptr ? &ap->paint : nullptr, &offset) ||
      w->bitmap.getPixels() == nullptr)
    return nullptr;
  if (offsetXY != nullptr && env->GetArrayLength(offsetXY) >= 2) {
    const jint xy[2] = {offset.fX, offset.fY};
    env->SetIntArrayRegion(offsetXY, 0, 2, xy);
  }
  const int width = w->bitmap.width();
  const int height = w->bitmap.height();
  return env->NewObject(g_bitmap_class, g_bitmap_ctor,
                        reinterpret_cast<jlong>(w.release()), width, height,
                        /*density=*/0, /*requestPremultiplied=*/JNI_TRUE,
                        /*ninePatchChunk=*/static_cast<jbyteArray>(nullptr),
                        /*ninePatchInsets=*/static_cast<jobject>(nullptr));
}
// Bitmap.asShared() / createAshmemBitmap(): on Android an immutable copy in
// shared memory, made so the pixels cross Binder without another copy (a
// notification's large icon). a4l sends no bitmap to another process, so an
// immutable heap copy answers both forms.
jobject Bitmap_nativeCopyAshmem(JNIEnv* env, jclass, jlong srcPtr) {
  auto* src = reinterpret_cast<AclBitmap*>(srcPtr);
  if (src == nullptr)
    return nullptr;
  return copy_bitmap(env, src, src->bitmap.colorType(), false);
}
jobject Bitmap_nativeCopyAshmemConfig(JNIEnv* env,
                                      jclass,
                                      jlong srcPtr,
                                      jint dstConfig) {
  return copy_bitmap(env, reinterpret_cast<AclBitmap*>(srcPtr),
                     config_to_ct(dstConfig), false);
}

// Bitmap.writeToParcel / CREATOR.createFromParcel. On Android the pixels cross
// Binder; on a4l a Parcel never leaves the process, and what parcels a Bitmap
// is a round trip in place (androidx media turns its metadata, artwork
// included, into the platform's through a Parcel). The layout is a4l's own:
// width, height, SkColorType, SkAlphaType, density, mutable, then the pixel
// rows as one byte array. Written through Parcel's Java methods, so it works
// with whichever Parcel backs the runtime.
struct ParcelIds {
  jmethodID write_int = nullptr;
  jmethodID write_bytes = nullptr;
  jmethodID read_int = nullptr;
  jmethodID create_bytes = nullptr;
};
bool parcel_ids(JNIEnv* env, jobject parcel, ParcelIds* ids) {
  jclass cls = env->GetObjectClass(parcel);
  ids->write_int = env->GetMethodID(cls, "writeInt", "(I)V");
  ids->write_bytes = env->GetMethodID(cls, "writeByteArray", "([B)V");
  ids->read_int = env->GetMethodID(cls, "readInt", "()I");
  ids->create_bytes = env->GetMethodID(cls, "createByteArray", "()[B");
  env->DeleteLocalRef(cls);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  return true;
}
// The color types a Bitmap.Config maps to; a parcel naming another is refused.
bool parcelable_color_type(int ct) {
  switch (ct) {
    case kAlpha_8_SkColorType:
    case kRGB_565_SkColorType:
    case kARGB_4444_SkColorType:
    case kRGBA_8888_SkColorType:
    case kBGRA_8888_SkColorType:
    case kRGBA_1010102_SkColorType:
    case kRGBA_F16_SkColorType:
      return true;
    default:
      return false;
  }
}
constexpr jint kMaxParcelBitmapSide = 32768;
jboolean Bitmap_nativeWriteToParcel(JNIEnv* env,
                                    jclass,
                                    jlong ptr,
                                    jint density,
                                    jobject parcel) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  ParcelIds ids;
  if (w == nullptr || parcel == nullptr || !parcel_ids(env, parcel, &ids))
    return JNI_FALSE;
  const SkImageInfo& info = w->bitmap.info();
  const void* pixels = w->bitmap.getPixels();
  if (pixels == nullptr || info.width() <= 0 || info.height() <= 0 ||
      !parcelable_color_type(info.colorType()))
    return JNI_FALSE;
  // Tightly packed rows: the bitmap's own row may carry padding.
  const size_t row = info.minRowBytes();
  const uint64_t total =
      static_cast<uint64_t>(row) * static_cast<uint64_t>(info.height());
  if (total > static_cast<uint64_t>(INT32_MAX))
    return JNI_FALSE;
  jbyteArray bytes = env->NewByteArray(static_cast<jsize>(total));
  if (bytes == nullptr) {
    env->ExceptionClear();  // out of memory: report failure, as Android does
    return JNI_FALSE;
  }
  const auto* src = static_cast<const jbyte*>(pixels);
  for (int y = 0; y < info.height(); ++y)
    env->SetByteArrayRegion(bytes, static_cast<jsize>(row * y),
                            static_cast<jsize>(row),
                            src + w->bitmap.rowBytes() * y);
  const jint head[] = {info.width(),
                       info.height(),
                       static_cast<jint>(info.colorType()),
                       static_cast<jint>(info.alphaType()),
                       density,
                       w->immutable ? 0 : 1};
  for (jint v : head) {
    env->CallVoidMethod(parcel, ids.write_int, v);
    if (env->ExceptionCheck())
      return JNI_FALSE;  // the Parcel's own exception goes to the caller
  }
  env->CallVoidMethod(parcel, ids.write_bytes, bytes);
  env->DeleteLocalRef(bytes);
  return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}
jobject Bitmap_nativeCreateFromParcel(JNIEnv* env, jclass, jobject parcel) {
  ParcelIds ids;
  if (parcel == nullptr || !parcel_ids(env, parcel, &ids))
    return nullptr;
  jint head[6];
  for (jint& v : head) {
    v = env->CallIntMethod(parcel, ids.read_int);
    if (env->ExceptionCheck())
      return nullptr;
  }
  auto* bytes =
      static_cast<jbyteArray>(env->CallObjectMethod(parcel, ids.create_bytes));
  if (env->ExceptionCheck() || bytes == nullptr)
    return nullptr;
  const jint width = head[0];
  const jint height = head[1];
  if (width <= 0 || height <= 0 || width > kMaxParcelBitmapSide ||
      height > kMaxParcelBitmapSide || !parcelable_color_type(head[2]) ||
      head[3] <= kUnknown_SkAlphaType || head[3] > kLastEnum_SkAlphaType)
    return nullptr;
  const SkImageInfo info = SkImageInfo::Make(
      width, height, static_cast<SkColorType>(head[2]),
      static_cast<SkAlphaType>(head[3]), SkColorSpace::MakeSRGB());
  const size_t row = info.minRowBytes();
  // 64-bit, and the sides are bounded above: the product cannot overflow.
  if (static_cast<uint64_t>(row) * static_cast<uint64_t>(height) !=
      static_cast<uint64_t>(env->GetArrayLength(bytes)))
    return nullptr;
  auto* w = new AclBitmap();
  if (!w->bitmap.tryAllocPixels(info)) {
    delete w;
    return nullptr;
  }
  auto* dst = static_cast<jbyte*>(w->bitmap.getPixels());
  for (int y = 0; y < height; ++y)
    env->GetByteArrayRegion(bytes, static_cast<jsize>(row * y),
                            static_cast<jsize>(row),
                            dst + w->bitmap.rowBytes() * y);
  w->immutable = (head[5] == 0);
  return env->NewObject(g_bitmap_class, g_bitmap_ctor,
                        reinterpret_cast<jlong>(w), width, height, head[4],
                        /*requestPremultiplied=*/JNI_TRUE,
                        /*ninePatchChunk=*/static_cast<jbyteArray>(nullptr),
                        /*ninePatchInsets=*/static_cast<jobject>(nullptr));
}

// Bitmap.compress(format, quality, OutputStream): encode the SkBitmap
// (PNG/JPEG/WEBP via the linked Skia encoders) and write the bytes to the Java
// OutputStream. CompressFormat ordinals: 0=JPEG, 1=PNG, 2=WEBP, 3=WEBP_LOSSY,
// 4=WEBP_LOSSLESS.
jboolean Bitmap_nativeCompress(JNIEnv* env,
                               jclass,
                               jlong ptr,
                               jint format,
                               jint quality,
                               jobject stream,
                               jbyteArray /*tempStorage*/) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr || stream == nullptr)
    return JNI_FALSE;
  SkPixmap pm;
  if (!w->bitmap.peekPixels(&pm))
    return JNI_FALSE;
  SkDynamicMemoryWStream out;
  bool ok = false;
  switch (format) {
    case 0: {  // JPEG
      SkJpegEncoder::Options o;
      o.fQuality = quality;
      ok = SkJpegEncoder::Encode(&out, pm, o);
      break;
    }
    case 2:
    case 3:
    case 4: {  // WEBP (lossy / lossless)
      SkWebpEncoder::Options o;
      o.fCompression = (format == 4) ? SkWebpEncoder::Compression::kLossless
                                     : SkWebpEncoder::Compression::kLossy;
      o.fQuality = static_cast<float>(quality);
      ok = SkWebpEncoder::Encode(&out, pm, o);
      break;
    }
    case 1:
    default: {  // PNG (lossless; quality ignored)
      SkPngEncoder::Options o;
      ok = SkPngEncoder::Encode(&out, pm, o);
      break;
    }
  }
  if (!ok)
    return JNI_FALSE;
  sk_sp<SkData> data = out.detachAsData();
  const jsize n = static_cast<jsize>(data->size());
  jbyteArray arr = env->NewByteArray(n);
  if (arr == nullptr)
    return JNI_FALSE;
  env->SetByteArrayRegion(arr, 0, n,
                          reinterpret_cast<const jbyte*>(data->data()));
  jclass os = env->FindClass("java/io/OutputStream");
  jmethodID write =
      os != nullptr ? env->GetMethodID(os, "write", "([BII)V") : nullptr;
  if (write != nullptr)
    env->CallVoidMethod(stream, write, arr, 0, n);
  env->DeleteLocalRef(arr);
  if (os != nullptr)
    env->DeleteLocalRef(os);
  return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}

jboolean Bitmap_nativeIsPremultiplied(JNIEnv*, jclass, jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return (w != nullptr && w->bitmap.alphaType() == kPremul_SkAlphaType)
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean Bitmap_nativeHasAlpha(JNIEnv*, jclass, jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return (w != nullptr && !w->bitmap.isOpaque()) ? JNI_TRUE : JNI_FALSE;
}
// a4l's SkBitmaps carry no mipmap chain (a hint set via Bitmap.setHasMipMap),
// so always false.
jboolean Bitmap_nativeHasMipMap(JNIEnv*, jclass, jlong) {
  return JNI_FALSE;
}

jint Bitmap_nativeConfig(JNIEnv*, jclass, jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  if (w == nullptr)
    return 0;
  if (w->frame)
    return 7;  // HARDWARE
  switch (w->bitmap.colorType()) {
    case kAlpha_8_SkColorType:
      return 1;
    case kRGB_565_SkColorType:
      return 3;
    default:
      return 5;  // ARGB_8888 (N32)
  }
}

// @CriticalNative — handle only, no JNIEnv/jclass (matches the framework
// annotation).
jboolean Bitmap_nativeIsImmutable(jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return (w != nullptr && w->immutable) ? JNI_TRUE : JNI_FALSE;
}
jboolean Bitmap_nativeIsBackedByAshmem(jlong) {
  return JNI_FALSE;
}  // @CriticalNative

// Bitmap lifecycle natives Compose's VectorPainter/DrawCache exercises (draws
// each vector into a cache Bitmap, then draws that). prepareToDraw is a
// GPU-upload hint (the draw path uploads anyway); generationId lets Compose
// detect pixel changes (SkBitmap tracks it); reconfigure resizes the cache. All
// normal JNI (env/jclass).
void Bitmap_nativePrepareToDraw(JNIEnv*, jclass, jlong) {}
jint Bitmap_nativeGenerationId(JNIEnv*, jclass, jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return w ? static_cast<jint>(w->bitmap.getGenerationID()) : 0;
}
jint Bitmap_nativeRowBytes(JNIEnv*, jclass, jlong ptr) {
  auto* w = reinterpret_cast<AclBitmap*>(ptr);
  return w ? static_cast<jint>(w->bitmap.rowBytes()) : 0;
}
void Bitmap_nativeSetImmutable(JNIEnv*, jclass, jlong ptr) {
  if (auto* w = reinterpret_cast<AclBitmap*>(ptr)) {
    w->immutable = true;
    drop_image(*w);  // its draws share the pixels from now on
  }
}
void Bitmap_nativeSetHasMipMap(JNIEnv*, jclass, jlong, jboolean) {}
void Bitmap_nativeSetPremultiplied(JNIEnv*, jclass, jlong, jboolean) {}
void Bitmap_nativeSetColorSpace(JNIEnv*, jclass, jlong, jlong) {}
void Bitmap_nativeRecycle(JNIEnv*, jclass, jlong ptr) {
  if (auto* w = reinterpret_cast<AclBitmap*>(ptr)) {
    w->bitmap.reset();
    w->frame.reset();
    drop_image(*w);
  }
}
void Bitmap_nativeReconfigure(JNIEnv*,
                              jclass,
                              jlong ptr,
                              jint w,
                              jint h,
                              jint config,
                              jboolean) {
  auto* b = reinterpret_cast<AclBitmap*>(ptr);
  if (b == nullptr)
    return;
  SkColorType ct = kN32_SkColorType;
  if (config == 1)
    ct = kAlpha_8_SkColorType;
  else if (config == 3)
    ct = kRGB_565_SkColorType;
  b->bitmap.allocPixels(SkImageInfo::Make(w, h, ct, kPremul_SkAlphaType));
  drop_image(*b);
}

// ── Canvas / BaseCanvas
// ─────────────────────────────────────────────────────────
jlong Canvas_nInitRaster(JNIEnv*,
                         jclass,
                         jlong bitmapHandle) {  // @FastNative (normal sig)
  auto* w = reinterpret_cast<AclBitmap*>(bitmapHandle);
  auto* rc = new AclRasterCanvas();
  rc->sk.reset(w != nullptr ? new SkCanvas(w->bitmap) : new SkCanvas());
  return reinterpret_cast<jlong>(rc) | kRasterTag;
}

// Canvas.setBitmap(bitmap): retarget a software canvas onto a new Bitmap (or an
// empty one when null), resetting matrix/clip — which falls out of building a
// fresh SkCanvas. Only raster canvases retarget; a recording/GPU handle here
// would be a caller error, so ignore it rather than corrupt the present canvas.
void Canvas_nSetBitmap(JNIEnv*, jclass, jlong canvas, jlong bitmapHandle) {
  if (!is_raster_handle(canvas))
    return;
  auto* w = reinterpret_cast<AclBitmap*>(bitmapHandle);
  raster_of(canvas)->picture.reset();
  raster_of(canvas)->sk.reset(w != nullptr ? new SkCanvas(w->bitmap)
                                           : new SkCanvas());
}

jlong Canvas_nGetNativeFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_canvas);
}

// DIAG (Compose draw-path investigation): count Canvas draw ops so we can tell
// whether a frame's content actually reaches the Skia canvas (vs a blank/white
// frame). acl_graphics_ profile_drawops() reads it; jvm_vm logs the per-frame
// delta.
std::atomic<std::uint64_t> g_draw_ops{0};
inline void tick_draw() {
  g_draw_ops.fetch_add(1, std::memory_order_relaxed);
}

void Canvas_nDrawColor(JNIEnv*, jclass, jlong canvas, jint color, jint mode) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  // The mode is a PorterDuff or BlendMode ordinal, the same numbers as
  // SkBlendMode: drawColor(0, CLEAR) erases, which src-over would not.
  const SkBlendMode bm =
      (mode >= 0 && mode <= static_cast<jint>(SkBlendMode::kLastMode))
          ? static_cast<SkBlendMode>(mode)
          : SkBlendMode::kSrcOver;
  if (c != nullptr)
    c->drawColor(static_cast<SkColor>(color), bm);
}

void Canvas_nDrawRect(JNIEnv*,
                      jclass,
                      jlong canvas,
                      jfloat l,
                      jfloat t,
                      jfloat r,
                      jfloat b,
                      jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  SkPaint* p = ap != nullptr ? &ap->paint : nullptr;
  if (c != nullptr)
    c->drawRect(SkRect::MakeLTRB(l, t, r, b), p ? *p : SkPaint());
}

void Canvas_nDrawLine(JNIEnv*,
                      jclass,
                      jlong canvas,
                      jfloat x0,
                      jfloat y0,
                      jfloat x1,
                      jfloat y1,
                      jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  SkPaint* p = ap != nullptr ? &ap->paint : nullptr;
  if (c != nullptr)
    c->drawLine(x0, y0, x1, y1, p ? *p : SkPaint());
}

// drawPoint, drawPoints and drawLines. A point is drawn as Skia draws one: a
// square or a round dot of the paint's stroke width, by its cap. pts holds x, y
// pairs from offset; count is the number of floats, as the Java side passes it,
// and drawLines takes them four to a line.
void Canvas_nDrawPoint(JNIEnv*,
                       jclass,
                       jlong canvas,
                       jfloat x,
                       jfloat y,
                       jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c != nullptr)
    c->drawPoint(x, y, ap != nullptr ? ap->paint : SkPaint());
}

void draw_point_array(JNIEnv* env,
                      jlong canvas,
                      jfloatArray pts,
                      jint offset,
                      jint count,
                      jlong paint,
                      SkCanvas::PointMode mode) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c == nullptr || pts == nullptr || offset < 0 || count < 2)
    return;
  const jsize len = env->GetArrayLength(pts);
  if (offset > len || count > len - offset)
    return;  // Canvas.java has checked this; a bad range draws nothing
  const std::size_t points = static_cast<std::size_t>(count) / 2;
  std::vector<jfloat> xy(points * 2);
  env->GetFloatArrayRegion(pts, offset, static_cast<jsize>(xy.size()),
                           xy.data());
  std::vector<SkPoint> sk(points);
  for (std::size_t i = 0; i < points; ++i)
    sk[i] = SkPoint::Make(xy[i * 2], xy[i * 2 + 1]);
  c->drawPoints(mode, sk.size(), sk.data(),
                ap != nullptr ? ap->paint : SkPaint());
}

void Canvas_nDrawPoints(JNIEnv* env,
                        jclass,
                        jlong canvas,
                        jfloatArray pts,
                        jint offset,
                        jint count,
                        jlong paint) {
  draw_point_array(env, canvas, pts, offset, count, paint,
                   SkCanvas::kPoints_PointMode);
}

void Canvas_nDrawLines(JNIEnv* env,
                       jclass,
                       jlong canvas,
                       jfloatArray pts,
                       jint offset,
                       jint count,
                       jlong paint) {
  draw_point_array(env, canvas, pts, offset, count, paint,
                   SkCanvas::kLines_PointMode);
}

void Canvas_nDrawOval(JNIEnv*,
                      jclass,
                      jlong canvas,
                      jfloat l,
                      jfloat t,
                      jfloat r,
                      jfloat b,
                      jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  SkPaint* p = ap != nullptr ? &ap->paint : nullptr;
  if (c != nullptr)
    c->drawOval(SkRect::MakeLTRB(l, t, r, b), p ? *p : SkPaint());
}

void Canvas_nDrawCircle(JNIEnv*,
                        jclass,
                        jlong canvas,
                        jfloat cx,
                        jfloat cy,
                        jfloat radius,
                        jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  SkPaint* p = ap != nullptr ? &ap->paint : nullptr;
  if (c != nullptr)
    c->drawCircle(cx, cy, radius, p ? *p : SkPaint());
}

void Canvas_nDrawArc(JNIEnv*,
                     jclass,
                     jlong canvas,
                     jfloat l,
                     jfloat t,
                     jfloat r,
                     jfloat b,
                     jfloat startAngle,
                     jfloat sweepAngle,
                     jboolean useCenter,
                     jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  SkPaint* p = ap != nullptr ? &ap->paint : nullptr;
  if (c != nullptr) {
    c->drawArc(SkRect::MakeLTRB(l, t, r, b), startAngle, sweepAngle, useCenter,
               p ? *p : SkPaint());
  }
}

void Canvas_nDrawRoundRect(JNIEnv*,
                           jclass,
                           jlong canvas,
                           jfloat l,
                           jfloat t,
                           jfloat r,
                           jfloat b,
                           jfloat rx,
                           jfloat ry,
                           jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  SkPaint* p = ap != nullptr ? &ap->paint : nullptr;
  if (c != nullptr)
    c->drawRoundRect(SkRect::MakeLTRB(l, t, r, b), rx, ry, p ? *p : SkPaint());
}

// nDrawPaint: the paint over the whole clip.
void Canvas_nDrawPaint(JNIEnv*, jclass, jlong canvas, jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c != nullptr && ap != nullptr)
    c->drawPaint(ap->paint);
}

// nDrawDoubleRoundRect: the area between an outer and an inner round rect,
// with one x and y radius for each.
void Canvas_nDrawDoubleRoundRectXY(JNIEnv*,
                                   jclass,
                                   jlong canvas,
                                   jfloat ol,
                                   jfloat ot,
                                   jfloat oright,
                                   jfloat ob,
                                   jfloat orx,
                                   jfloat ory,
                                   jfloat il,
                                   jfloat it,
                                   jfloat ir,
                                   jfloat ib,
                                   jfloat irx,
                                   jfloat iry,
                                   jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c == nullptr || ap == nullptr)
    return;
  c->drawDRRect(
      SkRRect::MakeRectXY(SkRect::MakeLTRB(ol, ot, oright, ob), orx, ory),
      SkRRect::MakeRectXY(SkRect::MakeLTRB(il, it, ir, ib), irx, iry),
      ap->paint);
}

// The same with eight radii for each rect: x and y for the top-left,
// top-right, bottom-right and bottom-left corners, the order SkRRect takes.
void Canvas_nDrawDoubleRoundRectRadii(JNIEnv* env,
                                      jclass,
                                      jlong canvas,
                                      jfloat ol,
                                      jfloat ot,
                                      jfloat oright,
                                      jfloat ob,
                                      jfloatArray outer_radii,
                                      jfloat il,
                                      jfloat it,
                                      jfloat ir,
                                      jfloat ib,
                                      jfloatArray inner_radii,
                                      jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c == nullptr || ap == nullptr || outer_radii == nullptr ||
      inner_radii == nullptr || env->GetArrayLength(outer_radii) < 8 ||
      env->GetArrayLength(inner_radii) < 8)
    return;
  jfloat o[8];
  jfloat i[8];
  env->GetFloatArrayRegion(outer_radii, 0, 8, o);
  env->GetFloatArrayRegion(inner_radii, 0, 8, i);
  SkVector ov[4];
  SkVector iv[4];
  for (int k = 0; k < 4; ++k) {
    ov[k].set(o[2 * k], o[2 * k + 1]);
    iv[k].set(i[2 * k], i[2 * k + 1]);
  }
  SkRRect outer;
  SkRRect inner;
  outer.setRectRadii(SkRect::MakeLTRB(ol, ot, oright, ob), ov);
  inner.setRectRadii(SkRect::MakeLTRB(il, it, ir, ib), iv);
  c->drawDRRect(outer, inner, ap->paint);
}

// nDrawRegion: the region filled with the paint.
void Canvas_nDrawRegion(JNIEnv*,
                        jclass,
                        jlong canvas,
                        jlong region,
                        jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* rgn = reinterpret_cast<SkRegion*>(region);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c != nullptr && rgn != nullptr && ap != nullptr)
    c->drawRegion(*rgn, ap->paint);
}

// nDrawText(String): draw text[start,end) at (x,y) using the Paint's SkFont +
// SkPaint. Latin/default-font path via SkCanvas::drawSimpleText — no
// Minikin/HarfBuzz shaping yet, so char indices are treated as UTF-8 byte
// offsets (correct for ASCII, the common case). Draw UTF-16 units [off,
// off+cnt) at (x,y) with the Paint's SkFont + SkPaint. No Minikin/HarfBuzz
// shaping yet — Skia does simple per-glyph layout (fine for Latin; complex
// scripts/RTL/bidi are a later shaping pass). The char[]/String draw + run
// variants all funnel here (context + RTL args are ignored without shaping).
void draw_utf16(SkCanvas* c,
                AclPaint* ap,
                const jchar* chars,
                int len,
                int off,
                int cnt,
                jfloat x,
                jfloat y) {
  if (c == nullptr || ap == nullptr || chars == nullptr)
    return;
  const int s = off < 0 ? 0 : off;
  const int n = (s + cnt > len) ? (len - s) : cnt;
  if (n <= 0)
    return;
  // Each run in its font, the pen moved on by the run before it.
  float pen = x + align_offset(ap, chars + s, n);
  for_each_font_run(
      ap->font, chars + s, n, [&](const SkFont& font, int start, int count) {
        const std::size_t bytes = static_cast<std::size_t>(count) * 2;
        c->drawSimpleText(chars + s + start, bytes, SkTextEncoding::kUTF16, pen,
                          y, font, ap->paint);
        if (start + count < n)
          pen += font.measureText(chars + s + start, bytes,
                                  SkTextEncoding::kUTF16, nullptr, &ap->paint);
      });
}
// nDrawText(String, start, end)
void Canvas_nDrawText(JNIEnv* env,
                      jclass,
                      jlong canvas,
                      jstring text,
                      jint start,
                      jint end,
                      jfloat x,
                      jfloat y,
                      jint /*flags*/,
                      jlong paint) {
  tick_draw();
  if (text == nullptr)
    return;
  const jchar* chars = env->GetStringChars(text, nullptr);
  if (chars != nullptr) {
    draw_utf16(canvas_sk(canvas), reinterpret_cast<AclPaint*>(paint), chars,
               env->GetStringLength(text), start, end - start, x, y);
    env->ReleaseStringChars(text, chars);
  }
}
// nDrawText(char[], index, count)
void Canvas_nDrawTextChars(JNIEnv* env,
                           jclass,
                           jlong canvas,
                           jcharArray text,
                           jint index,
                           jint count,
                           jfloat x,
                           jfloat y,
                           jint /*flags*/,
                           jlong paint) {
  tick_draw();
  if (text == nullptr)
    return;
  jchar* chars = env->GetCharArrayElements(text, nullptr);
  if (chars != nullptr) {
    draw_utf16(canvas_sk(canvas), reinterpret_cast<AclPaint*>(paint), chars,
               env->GetArrayLength(text), index, count, x, y);
    env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  }
}
// nDrawTextRun(String, start, end, contextStart, contextEnd, x, y, isRtl,
// paint)
void Canvas_nDrawTextRunString(JNIEnv* env,
                               jclass,
                               jlong canvas,
                               jstring text,
                               jint start,
                               jint end,
                               jint,
                               jint,
                               jfloat x,
                               jfloat y,
                               jboolean,
                               jlong paint) {
  tick_draw();
  if (text == nullptr)
    return;
  const jchar* chars = env->GetStringChars(text, nullptr);
  if (chars != nullptr) {
    draw_utf16(canvas_sk(canvas), reinterpret_cast<AclPaint*>(paint), chars,
               env->GetStringLength(text), start, end - start, x, y);
    env->ReleaseStringChars(text, chars);
  }
}
// nDrawTextRun(char[], start, count, contextStart, contextCount, x, y, isRtl,
// paint, precomputed)
void Canvas_nDrawTextRunChars(JNIEnv* env,
                              jclass,
                              jlong canvas,
                              jcharArray text,
                              jint start,
                              jint count,
                              jint,
                              jint,
                              jfloat x,
                              jfloat y,
                              jboolean,
                              jlong paint,
                              jlong) {
  tick_draw();
  if (text == nullptr)
    return;
  jchar* chars = env->GetCharArrayElements(text, nullptr);
  if (chars != nullptr) {
    draw_utf16(canvas_sk(canvas), reinterpret_cast<AclPaint*>(paint), chars,
               env->GetArrayLength(text), start, count, x, y);
    env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  }
}
// nDrawGlyphs(glyphIds, positions, glyphIdStart, positionStart, glyphCount,
// font, paint): pre-shaped glyphs (PrecomputedText path). Positions are
// absolute (x,y) pairs.
void Canvas_nDrawGlyphs(JNIEnv* env,
                        jclass,
                        jlong canvas,
                        jintArray glyphIds,
                        jfloatArray positions,
                        jint glyphIdStart,
                        jint positionStart,
                        jint glyphCount,
                        jlong /*font*/,
                        jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c == nullptr || ap == nullptr || glyphIds == nullptr ||
      positions == nullptr || glyphCount <= 0)
    return;
  jint* gids = env->GetIntArrayElements(glyphIds, nullptr);
  jfloat* pos = env->GetFloatArrayElements(positions, nullptr);
  if (gids != nullptr && pos != nullptr) {
    SkTextBlobBuilder builder;
    const SkTextBlobBuilder::RunBuffer& run =
        builder.allocRunPos(ap->font, glyphCount);
    for (int i = 0; i < glyphCount; ++i) {
      run.glyphs[i] = static_cast<uint16_t>(gids[glyphIdStart + i]);
      run.points()[i] = SkPoint::Make(pos[positionStart + 2 * i],
                                      pos[positionStart + 2 * i + 1]);
    }
    if (sk_sp<SkTextBlob> blob = builder.make())
      c->drawTextBlob(blob, 0, 0, ap->paint);
  }
  if (gids != nullptr)
    env->ReleaseIntArrayElements(glyphIds, gids, JNI_ABORT);
  if (pos != nullptr)
    env->ReleaseFloatArrayElements(positions, pos, JNI_ABORT);
}
// Text-on-path isn't modeled (SkCanvas dropped drawTextOnPath) — accepted, not
// drawn.
void Canvas_nDrawTextOnPathChars(JNIEnv*,
                                 jclass,
                                 jlong,
                                 jcharArray,
                                 jint,
                                 jint,
                                 jlong,
                                 jfloat,
                                 jfloat,
                                 jint,
                                 jlong) {}
void Canvas_nDrawTextOnPathString(JNIEnv*,
                                  jclass,
                                  jlong,
                                  jstring,
                                  jlong,
                                  jfloat,
                                  jfloat,
                                  jint,
                                  jlong) {}

// nDrawBitmap(left,top): draw a Bitmap at (left,top). paintOrZero may be 0 (no
// paint).
void Canvas_nDrawBitmap(JNIEnv*,
                        jclass,
                        jlong canvas,
                        jlong bitmapHandle,
                        jfloat left,
                        jfloat top,
                        jlong paint,
                        jint /*canvasDensity*/,
                        jint /*screenDensity*/,
                        jint /*bitmapDensity*/) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* b = reinterpret_cast<AclBitmap*>(bitmapHandle);
  if (c == nullptr || b == nullptr)
    return;
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (b->frame) {
    const SkRect all = SkRect::Make(b->bitmap.bounds());
    draw_frame(c, b->frame, all, all.makeOffset(left, top), bitmap_sampling(ap),
               ap != nullptr ? &ap->paint : nullptr);
    return;
  }
  if (sk_sp<SkImage> img = image_of(*b))
    c->drawImage(img.get(), left, top, bitmap_sampling(ap),
                 ap != nullptr ? &ap->paint : nullptr);
}

// nDrawBitmap(src,dst): draw a src sub-rect of a Bitmap into a dst rect
// (scaled).
void Canvas_nDrawBitmapRect(JNIEnv*,
                            jclass,
                            jlong canvas,
                            jlong bitmapHandle,
                            jfloat sl,
                            jfloat st,
                            jfloat sr,
                            jfloat sb,
                            jfloat dl,
                            jfloat dt,
                            jfloat dr,
                            jfloat db,
                            jlong paint,
                            jint /*screenDensity*/,
                            jint /*bitmapDensity*/) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* b = reinterpret_cast<AclBitmap*>(bitmapHandle);
  if (c == nullptr || b == nullptr)
    return;
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (b->frame) {
    draw_frame(c, b->frame, SkRect::MakeLTRB(sl, st, sr, sb),
               SkRect::MakeLTRB(dl, dt, dr, db), bitmap_sampling(ap),
               ap != nullptr ? &ap->paint : nullptr);
    return;
  }
  if (sk_sp<SkImage> img = image_of(*b))
    c->drawImageRect(img.get(), SkRect::MakeLTRB(sl, st, sr, sb),
                     SkRect::MakeLTRB(dl, dt, dr, db), bitmap_sampling(ap),
                     ap != nullptr ? &ap->paint : nullptr,
                     SkCanvas::kStrict_SrcRectConstraint);
}

// nDrawBitmapMatrix(canvas, bitmap, matrix, paint): draw a Bitmap transformed
// by an arbitrary Matrix. Canvas.drawBitmap(bitmap, Matrix, Paint) routes here;
// Glide's image pipeline (F-Droid app icons/screenshots) uses it heavily, so a
// missing native threw UnsatisfiedLinkError every frame — Glide caught it,
// invalidated, and retried, spinning the main thread (input latency) and
// leaving the image blank. Concat the matrix onto a saved CTM and draw at the
// origin (matches SkCanvas semantics AOSP's SkiaCanvas::drawBitmap(bitmap,
// matrix, paint) uses). paint may be 0 (no paint).
void Canvas_nDrawBitmapMatrix(JNIEnv*,
                              jclass,
                              jlong canvas,
                              jlong bitmapHandle,
                              jlong matrixHandle,
                              jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* b = reinterpret_cast<AclBitmap*>(bitmapHandle);
  if (c == nullptr || b == nullptr)
    return;
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  auto* mat = reinterpret_cast<SkMatrix*>(matrixHandle);
  if (b->frame) {
    SkAutoCanvasRestore restore(c, true);
    if (mat != nullptr)
      c->concat(*mat);
    const SkRect all = SkRect::Make(b->bitmap.bounds());
    draw_frame(c, b->frame, all, all, bitmap_sampling(ap),
               ap != nullptr ? &ap->paint : nullptr);
    return;
  }
  sk_sp<SkImage> img = image_of(*b);
  if (img == nullptr)
    return;
  SkAutoCanvasRestore acr(c, true);
  if (mat != nullptr)
    c->concat(*mat);
  c->drawImage(img.get(), 0, 0, bitmap_sampling(ap),
               ap != nullptr ? &ap->paint : nullptr);
}

void Canvas_nDrawPath(JNIEnv*, jclass, jlong canvas, jlong path, jlong paint) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* sp = reinterpret_cast<SkPath*>(path);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  if (c != nullptr && sp != nullptr) {
    // ACL_DRAWPATH_DIAG: for a "presents but black" app (a custom View that
    // draws its content as a path — S.N.A.K.E's snake, many games), log each
    // drawPath's path bounds (local + device), verb count, and the paint's
    // color/style/stroke, plus whether the clip is empty. Absence of ANY line
    // means the app's draw code never ran (content not produced — game not
    // started / no input), which is a different problem from an off-screen or
    // wrong-colored draw.
    if (getenv("ACL_DRAWPATH_DIAG") != nullptr) {
      const SkRect bb = sp->getBounds();
      const SkPaint& p = ap != nullptr ? ap->paint : SkPaint();
      const SkRect dev = c->getLocalToDeviceAs3x3().mapRect(bb);
      __android_log_print(4, "acl.drawpath",
                          "path bounds [%.1f,%.1f %.1fx%.1f] dev [%.1f,%.1f "
                          "%.1fx%.1f] verbs=%d "
                          "color=%08x style=%d strokeW=%.1f clipEmpty=%d",
                          bb.fLeft, bb.fTop, bb.width(), bb.height(), dev.fLeft,
                          dev.fTop, dev.width(), dev.height(), sp->countVerbs(),
                          p.getColor(), static_cast<int>(p.getStyle()),
                          p.getStrokeWidth(), c->isClipEmpty());
    }
    c->drawPath(*sp, ap != nullptr ? ap->paint : SkPaint());
  }
}

// ── Path (android.graphics.Path over SkPath)
// ──────────────────────────────────── Geometry mutators are the NORMAL JNI
// convention here (not @CriticalNative in this framework version);
// nReset/nRewind/nSetFillType ARE @CriticalNative (handle-only).
jlong Path_nInit(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new SkPath());
}
// Path(Path src) copy constructor: nInit(long nPath) clones the source SkPath
// (0 => empty).
jlong Path_nInitCopy(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<SkPath*>(src);
  return reinterpret_cast<jlong>(s != nullptr ? new SkPath(*s) : new SkPath());
}
jlong Path_nGetFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_path);
}
void Path_nMoveTo(JNIEnv*, jclass, jlong p, jfloat x, jfloat y) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->moveTo(x, y);
}
void Path_nLineTo(JNIEnv*, jclass, jlong p, jfloat x, jfloat y) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->lineTo(x, y);
}
void Path_nQuadTo(JNIEnv*,
                  jclass,
                  jlong p,
                  jfloat x1,
                  jfloat y1,
                  jfloat x2,
                  jfloat y2) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->quadTo(x1, y1, x2, y2);
}
void Path_nCubicTo(JNIEnv*,
                   jclass,
                   jlong p,
                   jfloat x1,
                   jfloat y1,
                   jfloat x2,
                   jfloat y2,
                   jfloat x3,
                   jfloat y3) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->cubicTo(x1, y1, x2, y2, x3, y3);
}
void Path_nClose(JNIEnv*, jclass, jlong p) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->close();
}
// Path.Direction: CW=0, CCW=1 (SkPathDirection matches).
void Path_nAddRect(JNIEnv*,
                   jclass,
                   jlong p,
                   jfloat l,
                   jfloat t,
                   jfloat r,
                   jfloat b,
                   jint dir) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->addRect(SkRect::MakeLTRB(l, t, r, b), static_cast<SkPathDirection>(dir));
}
void Path_nAddOval(JNIEnv*,
                   jclass,
                   jlong p,
                   jfloat l,
                   jfloat t,
                   jfloat r,
                   jfloat b,
                   jint dir) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->addOval(SkRect::MakeLTRB(l, t, r, b), static_cast<SkPathDirection>(dir));
}
void Path_nAddCircle(JNIEnv*,
                     jclass,
                     jlong p,
                     jfloat x,
                     jfloat y,
                     jfloat radius,
                     jint dir) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->addCircle(x, y, radius, static_cast<SkPathDirection>(dir));
}
void Path_nAddRoundRect(JNIEnv*,
                        jclass,
                        jlong p,
                        jfloat l,
                        jfloat t,
                        jfloat r,
                        jfloat b,
                        jfloat rx,
                        jfloat ry,
                        jint dir) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->addRoundRect(SkRect::MakeLTRB(l, t, r, b), rx, ry,
                    static_cast<SkPathDirection>(dir));
}
// Path.nApproximate(long, float) -> float[]: the path as line segments, three
// floats to a point: how far along the path's length it lies (0 to 1), x, y.
// PathInterpolator, an animation along a path (PathKeyframes) and
// PatternPathMotion are built on it.
//
// Done the way Android's hwui does it, so that an app gets the points it gets
// there. Every contour is walked. A curve is halved in its parameter until the
// middle of each piece is within `error` of the middle of its chord, and each
// point is the curve's own value: a line is its two ends and an easing curve a
// dozen points or so. A move adds a point at the length the path already has,
// so a path with a gap shows two points at one fraction.
//
// a4l used to step along the first contour at even lengths, a few hundred
// points to a curve. Where an easing curve is level in x at an end, as
// (1, 0, 1, 1) is, points next to each other differed by less than the
// arithmetic's error and one came out behind the one before it;
// PathInterpolator then threw
// "The Path cannot loop back on itself".
struct Flattened {
  std::vector<SkPoint> points;
  std::vector<float> lengths;  // the path's length up to each point
  // More points than any path needs. A tolerance near zero would otherwise
  // halve every curve down to the last bit of a float; past this the pieces
  // are taken as they are.
  static constexpr std::size_t kMost = std::size_t{1} << 20;

  void move(const SkPoint& p) {
    lengths.push_back(lengths.empty() ? 0.0f : lengths.back());
    points.push_back(p);
  }
  void line(const SkPoint& p) {
    if (points.empty()) {  // no move before it: from the origin
      points.push_back(SkPoint::Make(0, 0));
      lengths.push_back(0.0f);
    } else if (points.back() == p) {
      return;
    }
    lengths.push_back(lengths.back() + SkPoint::Distance(points.back(), p));
    points.push_back(p);
  }
};

// One coordinate of a cubic and of a quadratic at t, as sums of the control
// values times weights that are never negative. The ends come out exact.
float cubic_at(float t, float p0, float p1, float p2, float p3) {
  const float u = 1 - t;
  const float uu = u * u;
  const float tt = t * t;
  return (uu * u * p0) + (3 * uu * t * p1) + (3 * u * tt * p2) + (tt * t * p3);
}
float quad_at(float t, float p0, float p1, float p2) {
  const float u = 1 - t;
  return u * ((u * p0) + (t * p1)) + t * ((u * p1) + (t * p2));
}
SkPoint cubic_point(float t, const SkPoint* c) {
  return SkPoint::Make(cubic_at(t, c[0].x(), c[1].x(), c[2].x(), c[3].x()),
                       cubic_at(t, c[0].y(), c[1].y(), c[2].y(), c[3].y()));
}
SkPoint quad_point(float t, const SkPoint* c) {
  return SkPoint::Make(quad_at(t, c[0].x(), c[1].x(), c[2].x()),
                       quad_at(t, c[0].y(), c[1].y(), c[2].y()));
}

// The curve's point in the middle of [t0, t1], and whether it is further than
// the tolerance from the middle of the chord p0-p1. A coordinate that is not a
// number compares false, and the piece is then left whole.
bool off_chord(SkPoint (*at)(float, const SkPoint*),
               const SkPoint* c,
               float t0,
               const SkPoint& p0,
               float t1,
               const SkPoint& p1,
               float tol_sq,
               float* mid_t,
               SkPoint* mid) {
  *mid_t = (t0 + t1) / 2;
  *mid = at(*mid_t, c);
  const float dx = mid->x() - ((p0.x() + p1.x()) / 2);
  const float dy = mid->y() - ((p0.y() + p1.y()) / 2);
  return (dx * dx) + (dy * dy) > tol_sq;
}

// Adds a curve from its start to its end, left to right. A cubic can cross its
// chord at the middle (an S), which reads as flat, so a piece that passes is
// looked at once more at its first quarter; after the first piece that fails
// there the curve's bend has been found and the second look is dropped. The
// same pieces, in the same order, as hwui's map of t to point gives.
void flatten_curve(Flattened& out,
                   SkPoint (*at)(float, const SkPoint*),
                   const SkPoint* c,
                   float tol_sq,
                   bool second_look) {
  struct Piece {
    float t;
    SkPoint p;
  };
  std::vector<Piece> ends;  // right ends still to reach, nearest last
  ends.push_back({1.0f, at(1.0f, c)});
  float t0 = 0.0f;
  SkPoint p0 = at(0.0f, c);
  out.line(p0);
  while (!ends.empty()) {
    const Piece end = ends.back();
    float mid_t = 0.0f;
    SkPoint mid{};
    bool split = off_chord(at, c, t0, p0, end.t, end.p, tol_sq, &mid_t, &mid);
    if (!split && second_look) {
      float quarter_t = 0.0f;
      SkPoint quarter{};
      split =
          off_chord(at, c, t0, p0, mid_t, mid, tol_sq, &quarter_t, &quarter);
      if (split)
        second_look = false;
    }
    // Not below what a float can halve: with a tolerance of zero a piece
    // between two neighboring values of t would be split forever.
    if (split && mid_t > t0 && mid_t < end.t &&
        out.points.size() + ends.size() < Flattened::kMost) {
      ends.push_back({mid_t, mid});
      continue;
    }
    out.line(end.p);
    t0 = end.t;
    p0 = end.p;
    ends.pop_back();
  }
}

// A conic as quadratics, 2^n of them: one quadratic is off the conic by
// |(w - 1) / (4 (w + 1))| times its control points' second difference, and each
// halving of the conic quarters that. Skia's own count for a tolerance.
void flatten_conic(Flattened& out, const SkPoint* c, float w, float tol) {
  constexpr int kMostHalvings = 5;
  int halvings = 0;
  if (tol >= 0 && std::isfinite(tol) && c[0].isFinite() && c[1].isFinite() &&
      c[2].isFinite()) {
    const float k = (w - 1) / (4 * (w + 1));
    const float ex = k * (c[0].x() - (2 * c[1].x()) + c[2].x());
    const float ey = k * (c[0].y() - (2 * c[1].y()) + c[2].y());
    float err = std::sqrt((ex * ex) + (ey * ey));
    for (; halvings < kMostHalvings; ++halvings) {
      if (err <= tol)
        break;
      err *= 0.25f;
    }
  }
  SkPoint quads[1 + (2 * (1 << kMostHalvings))];
  const int n =
      SkPath::ConvertConicToQuads(c[0], c[1], c[2], w, quads, halvings);
  // The tolerance is not squared here, as it is not on Android.
  for (int i = 0; i < n && i < (1 << kMostHalvings); ++i)
    flatten_curve(out, quad_point, quads + (i * 2), tol, false);
}

jfloatArray Path_nApproximate(JNIEnv* env, jclass, jlong p, jfloat error) {
  auto* path = reinterpret_cast<SkPath*>(p);
  if (path == nullptr)
    return env->NewFloatArray(0);
  Flattened out;
  const float tol_sq = error * error;
  SkPath::Iter iter(*path, false);
  SkPoint c[4];
  for (SkPath::Verb verb = iter.next(c); verb != SkPath::kDone_Verb;
       verb = iter.next(c)) {
    switch (verb) {
      case SkPath::kMove_Verb:
        out.move(c[0]);
        break;
      case SkPath::kLine_Verb:
        out.line(c[1]);
        break;
      case SkPath::kQuad_Verb:
        flatten_curve(out, quad_point, c, tol_sq, false);
        break;
      case SkPath::kConic_Verb:
        flatten_conic(out, c, iter.conicWeight(), error / 2);
        break;
      case SkPath::kCubic_Verb:
        flatten_curve(out, cubic_point, c, tol_sq, true);
        break;
      case SkPath::kClose_Verb:
        out.line(c[0]);
        break;
      default:
        break;
    }
  }
  // Nothing but a move, which the walk leaves out: that point. No path: the
  // origin.
  if (out.points.empty())
    out.move(path->countVerbs() == 1 ? path->getPoint(0) : SkPoint::Make(0, 0));
  float total = out.lengths.back();
  if (!(total > 0.0f)) {  // one place from start to end
    out.points.push_back(out.points.back());
    out.lengths.push_back(1.0f);
    total = 1.0f;
  }
  std::vector<float> flat;
  flat.reserve(out.points.size() * 3);
  for (std::size_t i = 0; i < out.points.size(); ++i) {
    flat.push_back(out.lengths[i] / total);
    flat.push_back(out.points[i].x());
    flat.push_back(out.points[i].y());
  }
  jfloatArray arr = env->NewFloatArray(static_cast<jsize>(flat.size()));
  if (arr == nullptr)
    return nullptr;  // OutOfMemoryError is pending
  env->SetFloatArrayRegion(arr, 0, static_cast<jsize>(flat.size()),
                           flat.data());
  return arr;
}
// Relative + arc + compound path ops — Compose vector graphics (Material icons,
// shapes, clip paths) build geometry through these. All normal JNI (env/jclass)
// except the two boolean queries below.
void Path_nRMoveTo(JNIEnv*, jclass, jlong p, jfloat dx, jfloat dy) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->rMoveTo(dx, dy);
}
void Path_nRLineTo(JNIEnv*, jclass, jlong p, jfloat dx, jfloat dy) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->rLineTo(dx, dy);
}
void Path_nRQuadTo(JNIEnv*,
                   jclass,
                   jlong p,
                   jfloat dx1,
                   jfloat dy1,
                   jfloat dx2,
                   jfloat dy2) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->rQuadTo(dx1, dy1, dx2, dy2);
}
void Path_nRCubicTo(JNIEnv*,
                    jclass,
                    jlong p,
                    jfloat x1,
                    jfloat y1,
                    jfloat x2,
                    jfloat y2,
                    jfloat x3,
                    jfloat y3) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->rCubicTo(x1, y1, x2, y2, x3, y3);
}
void Path_nArcTo(JNIEnv*,
                 jclass,
                 jlong p,
                 jfloat l,
                 jfloat t,
                 jfloat r,
                 jfloat b,
                 jfloat start,
                 jfloat sweep,
                 jboolean forceMoveTo) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->arcTo(SkRect::MakeLTRB(l, t, r, b), start, sweep, forceMoveTo);
}
void Path_nAddArc(JNIEnv*,
                  jclass,
                  jlong p,
                  jfloat l,
                  jfloat t,
                  jfloat r,
                  jfloat b,
                  jfloat start,
                  jfloat sweep) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->addArc(SkRect::MakeLTRB(l, t, r, b), start, sweep);
}
void Path_nAddRoundRect8(JNIEnv* env,
                         jclass,
                         jlong p,
                         jfloat l,
                         jfloat t,
                         jfloat r,
                         jfloat b,
                         jfloatArray radii,
                         jint dir) {
  auto* s = reinterpret_cast<SkPath*>(p);
  if (s == nullptr || radii == nullptr)
    return;
  jfloat rad[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  const jsize n = env->GetArrayLength(radii);
  env->GetFloatArrayRegion(radii, 0, n < 8 ? n : 8, rad);
  const SkVector v[4] = {
      {rad[0], rad[1]}, {rad[2], rad[3]}, {rad[4], rad[5]}, {rad[6], rad[7]}};
  SkRRect rr;
  rr.setRectRadii(SkRect::MakeLTRB(l, t, r, b), v);
  s->addRRect(rr, static_cast<SkPathDirection>(dir));
}
void Path_nAddPath(JNIEnv*, jclass, jlong p, jlong src) {
  auto* s = reinterpret_cast<SkPath*>(p);
  auto* q = reinterpret_cast<SkPath*>(src);
  if (s && q)
    s->addPath(*q);
}
void Path_nAddPathOffset(JNIEnv*,
                         jclass,
                         jlong p,
                         jlong src,
                         jfloat dx,
                         jfloat dy) {
  auto* s = reinterpret_cast<SkPath*>(p);
  auto* q = reinterpret_cast<SkPath*>(src);
  if (s && q)
    s->addPath(*q, dx, dy);
}
void Path_nAddPathMatrix(JNIEnv*, jclass, jlong p, jlong src, jlong m) {
  auto* s = reinterpret_cast<SkPath*>(p);
  auto* q = reinterpret_cast<SkPath*>(src);
  auto* mat = reinterpret_cast<SkMatrix*>(m);
  if (s && q && mat)
    s->addPath(*q, *mat);
}
void Path_nOffset(JNIEnv*, jclass, jlong p, jfloat dx, jfloat dy) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->offset(dx, dy);
}
void Path_nSet(JNIEnv*, jclass, jlong p, jlong src) {
  auto* s = reinterpret_cast<SkPath*>(p);
  auto* q = reinterpret_cast<SkPath*>(src);
  if (s && q)
    *s = *q;
}
void Path_nTransform(JNIEnv*, jclass, jlong p, jlong m) {
  auto* s = reinterpret_cast<SkPath*>(p);
  auto* mat = reinterpret_cast<SkMatrix*>(m);
  if (s && mat)
    s->transform(*mat);
}
void Path_nTransformDst(JNIEnv*, jclass, jlong p, jlong m, jlong dst) {
  auto* s = reinterpret_cast<SkPath*>(p);
  auto* mat = reinterpret_cast<SkMatrix*>(m);
  auto* d = reinterpret_cast<SkPath*>(dst);
  if (s && mat && d)
    s->transform(*mat, d);
}
void Path_nSetLastPoint(JNIEnv*, jclass, jlong p, jfloat x, jfloat y) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->setLastPt(x, y);
}
void Path_nIncReserve(JNIEnv*, jclass, jlong p, jint n) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->incReserve(static_cast<int>(n));
}
void Path_nComputeBounds(JNIEnv* env, jclass, jlong p, jobject rectf) {
  if (rectf == nullptr)
    return;
  auto* s = reinterpret_cast<SkPath*>(p);
  const SkRect b = s ? s->computeTightBounds() : SkRect::MakeEmpty();
  jclass c = env->GetObjectClass(rectf);
  env->SetFloatField(rectf, env->GetFieldID(c, "left", "F"), b.fLeft);
  env->SetFloatField(rectf, env->GetFieldID(c, "top", "F"), b.fTop);
  env->SetFloatField(rectf, env->GetFieldID(c, "right", "F"), b.fRight);
  env->SetFloatField(rectf, env->GetFieldID(c, "bottom", "F"), b.fBottom);
}
jboolean Path_nIsRect(JNIEnv* env, jclass, jlong p, jobject rectf) {
  auto* s = reinterpret_cast<SkPath*>(p);
  if (s == nullptr)
    return JNI_FALSE;
  SkRect r;
  const bool isr = s->isRect(&r);
  if (isr && rectf != nullptr) {
    jclass c = env->GetObjectClass(rectf);
    env->SetFloatField(rectf, env->GetFieldID(c, "left", "F"), r.fLeft);
    env->SetFloatField(rectf, env->GetFieldID(c, "top", "F"), r.fTop);
    env->SetFloatField(rectf, env->GetFieldID(c, "right", "F"), r.fRight);
    env->SetFloatField(rectf, env->GetFieldID(c, "bottom", "F"), r.fBottom);
  }
  return isr ? JNI_TRUE : JNI_FALSE;
}
// Path.Op enum matches SkPathOp 1:1
// (DIFFERENCE/INTERSECT/UNION/XOR/REVERSE_DIFFERENCE = 0..4).
jboolean Path_nOp(JNIEnv*, jclass, jlong p1, jlong p2, jint op, jlong result) {
  auto* a = reinterpret_cast<SkPath*>(p1);
  auto* b = reinterpret_cast<SkPath*>(p2);
  auto* out = reinterpret_cast<SkPath*>(result);
  return (a && b && out && Op(*a, *b, static_cast<SkPathOp>(op), out))
             ? JNI_TRUE
             : JNI_FALSE;
}
// @CriticalNative — handle-only.
jboolean Path_nIsEmpty(jlong p) {
  auto* s = reinterpret_cast<SkPath*>(p);
  return (s && s->isEmpty()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Path_nIsConvex(jlong p) {
  auto* s = reinterpret_cast<SkPath*>(p);
  return (s && s->isConvex()) ? JNI_TRUE : JNI_FALSE;
}
void Path_nReset(jlong p) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->reset();
}
void Path_nRewind(jlong p) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->rewind();
}
// Path.FillType: WINDING=0, EVEN_ODD=1, INVERSE_WINDING=2, INVERSE_EVEN_ODD=3
// (SkPathFillType matches).
void Path_nSetFillType(jlong p, jint ft) {
  if (auto* s = reinterpret_cast<SkPath*>(p))
    s->setFillType(static_cast<SkPathFillType>(ft));
}
jint Path_nGetFillType(jlong p) {
  auto* s = reinterpret_cast<SkPath*>(p);
  return s ? static_cast<jint>(s->getFillType())
           : 0;  // Path.FillType.nativeInt == SkPathFillType
}

// ── Canvas transform/clip — all @CriticalNative (handle-only, no
// JNIEnv/jclass) ──
jint Canvas_nSave(jlong canvas, jint /*saveFlags*/) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return 0;
  recorder_note_save(canvas);
  return c->save();
}
// Canvas.saveLayerAlpha — an offscreen layer composited back at `alpha`
// (fades/cross-fades, Compose graphicsLayer alpha). @CriticalNative
// (handle-only, no env). Returns the save count.
jint Canvas_nSaveLayerAlpha(jlong canvas,
                            jfloat l,
                            jfloat t,
                            jfloat r,
                            jfloat b,
                            jint alpha) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return 0;
  recorder_note_save(canvas);
  const SkRect bounds = SkRect::MakeLTRB(l, t, r, b);
  return c->saveLayerAlpha(&bounds, static_cast<U8CPU>(alpha & 0xff));
}
// nSaveLayer(l, t, r, b, paint): a layer composited through the paint (its
// alpha, blend mode and color filter) at restore. The paint may be 0.
jint Canvas_nSaveLayer(jlong canvas,
                       jfloat l,
                       jfloat t,
                       jfloat r,
                       jfloat b,
                       jlong paint) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return 0;
  recorder_note_save(canvas);
  const SkRect bounds = SkRect::MakeLTRB(l, t, r, b);
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  return c->saveLayer(&bounds, ap != nullptr ? &ap->paint : nullptr);
}
void Canvas_nSkew(jlong canvas, jfloat sx, jfloat sy) {
  auto* c = canvas_sk(canvas);
  if (c != nullptr)
    c->skew(sx, sy);
}
jboolean Canvas_nIsOpaque(jlong canvas) {
  auto* c = canvas_sk(canvas);
  return (c != nullptr && c->imageInfo().isOpaque()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Canvas_nRestore(jlong canvas) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr || c->getSaveCount() <= 1)
    return JNI_FALSE;
  recorder_note_restore(canvas);
  c->restore();
  return JNI_TRUE;
}
void Canvas_nRestoreToCount(jlong canvas, jint saveCount) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return;
  recorder_note_restore_to(canvas, saveCount);
  c->restoreToCount(saveCount);
}
// View fading edges: saveUnclippedLayer saves a layer over a rect WITHOUT
// clipping subsequent draws to it; restoreUnclippedLayer composites it with a
// gradient paint that fades the edge to transparent. a4l's first cut treats the
// pair as a plain save/restore — content renders correctly and scrolling works;
// the cosmetic edge-fade gradient is not yet applied. This exists to stop the
// UnsatisfiedLink that took down ANY fading-edge
// ScrollView/ListView/RecyclerView/EditText. Both @CriticalNative.
jint Canvas_nSaveUnclippedLayer(jlong canvas, jint, jint, jint, jint) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return 1;
  recorder_note_save(canvas);
  return c->save();
}
void Canvas_nRestoreUnclippedLayer(jlong canvas,
                                   jint saveCount,
                                   jlong /*paint*/) {
  auto* c = canvas_sk(canvas);
  if (c != nullptr && saveCount >= 1) {
    recorder_note_restore_to(canvas, saveCount);
    c->restoreToCount(saveCount);
  }
}
jint Canvas_nGetSaveCount(jlong canvas) {
  auto* c = canvas_sk(canvas);
  return c != nullptr ? c->getSaveCount() : 0;
}
jint Canvas_nGetWidth(jlong canvas) {  // @CriticalNative
  auto* c = canvas_sk(canvas);
  return c != nullptr ? c->getBaseLayerSize().width() : 0;
}
jint Canvas_nGetHeight(jlong canvas) {  // @CriticalNative
  auto* c = canvas_sk(canvas);
  return c != nullptr ? c->getBaseLayerSize().height() : 0;
}
void Canvas_nTranslate(jlong canvas, jfloat dx, jfloat dy) {
  auto* c = canvas_sk(canvas);
  if (c != nullptr)
    c->translate(dx, dy);
}
void Canvas_nScale(jlong canvas, jfloat sx, jfloat sy) {
  auto* c = canvas_sk(canvas);
  if (c != nullptr)
    c->scale(sx, sy);
}
void Canvas_nRotate(jlong canvas, jfloat degrees) {
  auto* c = canvas_sk(canvas);
  if (c != nullptr)
    c->rotate(degrees);
}
// Region.Op nativeInt: 0=DIFFERENCE, 1=INTERSECT (default clipRect), others map
// to intersect (modern Skia only has Intersect/Difference). Returns whether the
// clip is non-empty.
jboolean Canvas_nClipRect(jlong canvas,
                          jfloat l,
                          jfloat t,
                          jfloat r,
                          jfloat b,
                          jint regionOp) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return JNI_FALSE;
  c->clipRect(SkRect::MakeLTRB(l, t, r, b),
              regionOp == 0 ? SkClipOp::kDifference : SkClipOp::kIntersect,
              /*doAA=*/false);
  return c->isClipEmpty() ? JNI_FALSE : JNI_TRUE;
}
// @CriticalNative — clip to a Path. Same Region.Op mapping as nClipRect above.
// Antialiased, unlike the rect clip: a path clip is usually a curve (a
// rounded-corner background, a shaped container), and AOSP's
// SkiaCanvas::clipPath passes doAA=true for exactly that reason — without it
// every such edge is visibly stair-stepped.
//
// Real apps reach this early: SVS.pdfinspector's view tree hit it inside
// DecorView.draw -> ViewGroup.dispatchDraw -> View.draw, and an unimplemented
// native there does not just skip a clip — it throws UnsatisfiedLinkError out
// of the middle of the draw.
jboolean Canvas_nClipPath(jlong canvas, jlong path, jint regionOp) {
  auto* c = canvas_sk(canvas);
  auto* p = reinterpret_cast<SkPath*>(path);
  if (c == nullptr || p == nullptr)
    return JNI_FALSE;
  c->clipPath(*p, regionOp == 0 ? SkClipOp::kDifference : SkClipOp::kIntersect,
              /*doAA=*/true);
  return c->isClipEmpty() ? JNI_FALSE : JNI_TRUE;
}
// nGetClipBounds(canvas, Rect): the current clip's local-space integer bounds
// (false if empty). Regular native (takes a Rect object), unlike the
// @CriticalNative clip ops above.
jboolean Canvas_nGetClipBounds(JNIEnv* env,
                               jclass,
                               jlong canvas,
                               jobject bounds) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return JNI_FALSE;
  const SkRect local = c->getLocalClipBounds();
  if (local.isEmpty())
    return JNI_FALSE;
  const SkIRect r = local.roundOut();
  if (bounds != nullptr) {
    jclass rc = env->GetObjectClass(bounds);
    jmethodID set = env->GetMethodID(rc, "set", "(IIII)V");
    if (set != nullptr)
      env->CallVoidMethod(bounds, set, r.left(), r.top(), r.right(),
                          r.bottom());
    env->DeleteLocalRef(rc);
  }
  return JNI_TRUE;
}
// @CriticalNative — concat the CTM with the Matrix.
void Canvas_nConcat(jlong canvas, jlong matrix) {
  auto* c = canvas_sk(canvas);
  auto* m = reinterpret_cast<SkMatrix*>(matrix);
  if (c != nullptr && m != nullptr)
    c->concat(*m);
}
// ---- android.graphics.Camera ------------------------------------------------
// A 3D transform flattened to a Matrix: what a legacy Animation that rotates a
// View about X or Y builds each frame (Rotate3dAnimation and its many copies).
// Not the device camera. Skia's Sk3DView is the class AOSP's Camera wraps, and
// it is in the libskia this library links. Without these natives the
// constructor threw UnsatisfiedLinkError from inside View.draw: WhatsApp
// animates a message it has just sent with one, and the conversation list
// stopped drawing.
jfieldID g_camera_instance = nullptr;  // Camera.native_instance (J)

Sk3DView* camera_of(JNIEnv* env, jobject obj) {
  if (g_camera_instance == nullptr)
    return nullptr;
  return reinterpret_cast<Sk3DView*>(env->GetLongField(obj, g_camera_instance));
}
void Camera_nativeConstructor(JNIEnv* env, jobject obj) {
  if (g_camera_instance != nullptr)
    env->SetLongField(obj, g_camera_instance,
                      reinterpret_cast<jlong>(new Sk3DView));
}
// From finalize(), which zeroes the field after; cleared here too so a second
// call frees nothing.
void Camera_nativeDestructor(JNIEnv* env, jobject obj) {
  delete camera_of(env, obj);
  if (g_camera_instance != nullptr)
    env->SetLongField(obj, g_camera_instance, 0);
}
void Camera_save(JNIEnv* env, jobject obj) {
  if (auto* v = camera_of(env, obj))
    v->save();
}
void Camera_restore(JNIEnv* env, jobject obj) {
  if (auto* v = camera_of(env, obj))
    v->restore();
}
void Camera_translate(JNIEnv* env, jobject obj, jfloat x, jfloat y, jfloat z) {
  if (auto* v = camera_of(env, obj))
    v->translate(x, y, z);
}
void Camera_rotateX(JNIEnv* env, jobject obj, jfloat deg) {
  if (auto* v = camera_of(env, obj))
    v->rotateX(deg);
}
void Camera_rotateY(JNIEnv* env, jobject obj, jfloat deg) {
  if (auto* v = camera_of(env, obj))
    v->rotateY(deg);
}
void Camera_rotateZ(JNIEnv* env, jobject obj, jfloat deg) {
  if (auto* v = camera_of(env, obj))
    v->rotateZ(deg);
}
void Camera_rotate(JNIEnv* env, jobject obj, jfloat x, jfloat y, jfloat z) {
  if (auto* v = camera_of(env, obj)) {
    v->rotateX(x);
    v->rotateY(y);
    v->rotateZ(z);
  }
}
void Camera_setLocation(JNIEnv* env,
                        jobject obj,
                        jfloat x,
                        jfloat y,
                        jfloat z) {
  if (auto* v = camera_of(env, obj))
    v->setCameraLocation(x, y, z);
}
jfloat Camera_getLocationX(JNIEnv* env, jobject obj) {
  auto* v = camera_of(env, obj);
  return v != nullptr ? v->getCameraLocationX() : 0.0f;
}
jfloat Camera_getLocationY(JNIEnv* env, jobject obj) {
  auto* v = camera_of(env, obj);
  return v != nullptr ? v->getCameraLocationY() : 0.0f;
}
jfloat Camera_getLocationZ(JNIEnv* env, jobject obj) {
  auto* v = camera_of(env, obj);
  return v != nullptr ? v->getCameraLocationZ() : 0.0f;
}
void Camera_nativeGetMatrix(JNIEnv* env, jobject obj, jlong matrix) {
  auto* v = camera_of(env, obj);
  auto* m = reinterpret_cast<SkMatrix*>(matrix);
  if (v != nullptr && m != nullptr)
    v->getMatrix(m);
}
void Camera_nativeApplyToCanvas(JNIEnv* env, jobject obj, jlong canvas) {
  auto* v = camera_of(env, obj);
  auto* c = canvas_sk(canvas);
  if (v == nullptr || c == nullptr)
    return;
  SkMatrix m;
  v->getMatrix(&m);
  c->concat(m);
}
jfloat Camera_dotWithNormal(JNIEnv* env,
                            jobject obj,
                            jfloat x,
                            jfloat y,
                            jfloat z) {
  auto* v = camera_of(env, obj);
  return v != nullptr ? v->dotWithNormal(x, y, z) : 0.0f;
}

// @CriticalNative — replace the CTM with the Matrix (matrix==0 → identity).
void Canvas_nSetMatrix(jlong canvas, jlong matrix) {
  auto* c = canvas_sk(canvas);
  if (c == nullptr)
    return;
  c->resetMatrix();
  if (auto* m = reinterpret_cast<SkMatrix*>(matrix))
    c->concat(*m);
}
// @CriticalNative — read the CTM into the Matrix.
void Canvas_nGetMatrix(jlong canvas, jlong matrix) {
  auto* c = canvas_sk(canvas);
  auto* m = reinterpret_cast<SkMatrix*>(matrix);
  if (c != nullptr && m != nullptr)
    *m = c->getTotalMatrix();
}
// @CriticalNative — true if the rect/path is wholly outside the current clip
// (cull hint). ViewGroup.drawChild calls this per child.
jboolean Canvas_nQuickRejectRect(jlong canvas,
                                 jfloat l,
                                 jfloat t,
                                 jfloat r,
                                 jfloat b) {
  auto* c = canvas_sk(canvas);
  return (c != nullptr && c->quickReject(SkRect::MakeLTRB(l, t, r, b)))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean Canvas_nQuickRejectPath(jlong canvas, jlong path) {
  auto* c = canvas_sk(canvas);
  auto* p = reinterpret_cast<SkPath*>(path);
  return (c != nullptr && p != nullptr && c->quickReject(*p)) ? JNI_TRUE
                                                              : JNI_FALSE;
}

// ── Matrix (android.graphics.Matrix over SkMatrix) — 9-value layout matches
// get9/set9 ──
jlong Matrix_nCreate(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<SkMatrix*>(src);
  return reinterpret_cast<jlong>(s != nullptr ? new SkMatrix(*s)
                                              : new SkMatrix());
}
jlong Matrix_nGetNativeFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_matrix);
}
// @FastNative
void Matrix_nGetValues(JNIEnv* env, jclass, jlong obj, jfloatArray values) {
  auto* m = reinterpret_cast<SkMatrix*>(obj);
  if (m == nullptr || values == nullptr)
    return;
  float buf[9];
  m->get9(buf);
  env->SetFloatArrayRegion(values, 0, 9, buf);
}
// @FastNative
void Matrix_nSetValues(JNIEnv* env, jclass, jlong obj, jfloatArray values) {
  auto* m = reinterpret_cast<SkMatrix*>(obj);
  if (m == nullptr || values == nullptr)
    return;
  float buf[9];
  env->GetFloatArrayRegion(values, 0, 9, buf);
  m->set9(buf);
}
// @CriticalNative — handle-only.
void Matrix_nReset(jlong obj) {
  if (auto* m = reinterpret_cast<SkMatrix*>(obj))
    m->reset();
}
void Matrix_nSet(jlong obj, jlong other) {
  auto* m = reinterpret_cast<SkMatrix*>(obj);
  auto* o = reinterpret_cast<SkMatrix*>(other);
  if (m != nullptr && o != nullptr)
    *m = *o;
}
void Matrix_nSetConcat(jlong obj, jlong a, jlong b) {
  auto* m = reinterpret_cast<SkMatrix*>(obj);
  auto* A = reinterpret_cast<SkMatrix*>(a);
  auto* B = reinterpret_cast<SkMatrix*>(b);
  if (m != nullptr && A != nullptr && B != nullptr)
    m->setConcat(*A, *B);
}
// The set/pre/post transform API — all @CriticalNative (handle + primitives),
// SkMatrix ops.
#define MTX(p)                              \
  auto* m = reinterpret_cast<SkMatrix*>(p); \
  if (m == nullptr)                         \
  return
void Matrix_nSetTranslate(jlong p, jfloat dx, jfloat dy) {
  MTX(p);
  m->setTranslate(dx, dy);
}
void Matrix_nSetScale4(jlong p, jfloat sx, jfloat sy, jfloat px, jfloat py) {
  MTX(p);
  m->setScale(sx, sy, px, py);
}
void Matrix_nSetScale2(jlong p, jfloat sx, jfloat sy) {
  MTX(p);
  m->setScale(sx, sy);
}
void Matrix_nSetRotate3(jlong p, jfloat d, jfloat px, jfloat py) {
  MTX(p);
  m->setRotate(d, px, py);
}
void Matrix_nSetRotate1(jlong p, jfloat d) {
  MTX(p);
  m->setRotate(d);
}
void Matrix_nSetSkew4(jlong p, jfloat kx, jfloat ky, jfloat px, jfloat py) {
  MTX(p);
  m->setSkew(kx, ky, px, py);
}
void Matrix_nSetSkew2(jlong p, jfloat kx, jfloat ky) {
  MTX(p);
  m->setSkew(kx, ky);
}
void Matrix_nSetSinCos4(jlong p, jfloat s, jfloat c, jfloat px, jfloat py) {
  MTX(p);
  m->setSinCos(s, c, px, py);
}
void Matrix_nSetSinCos2(jlong p, jfloat s, jfloat c) {
  MTX(p);
  m->setSinCos(s, c);
}
void Matrix_nPreTranslate(jlong p, jfloat dx, jfloat dy) {
  MTX(p);
  m->preTranslate(dx, dy);
}
void Matrix_nPreScale4(jlong p, jfloat sx, jfloat sy, jfloat px, jfloat py) {
  MTX(p);
  m->preScale(sx, sy, px, py);
}
void Matrix_nPreScale2(jlong p, jfloat sx, jfloat sy) {
  MTX(p);
  m->preScale(sx, sy);
}
void Matrix_nPreRotate3(jlong p, jfloat d, jfloat px, jfloat py) {
  MTX(p);
  m->preRotate(d, px, py);
}
void Matrix_nPreRotate1(jlong p, jfloat d) {
  MTX(p);
  m->preRotate(d);
}
void Matrix_nPreSkew4(jlong p, jfloat kx, jfloat ky, jfloat px, jfloat py) {
  MTX(p);
  m->preSkew(kx, ky, px, py);
}
void Matrix_nPreSkew2(jlong p, jfloat kx, jfloat ky) {
  MTX(p);
  m->preSkew(kx, ky);
}
void Matrix_nPreConcat(jlong p, jlong o) {
  MTX(p);
  if (auto* mo = reinterpret_cast<SkMatrix*>(o))
    m->preConcat(*mo);
}
void Matrix_nPostTranslate(jlong p, jfloat dx, jfloat dy) {
  MTX(p);
  m->postTranslate(dx, dy);
}
void Matrix_nPostScale4(jlong p, jfloat sx, jfloat sy, jfloat px, jfloat py) {
  MTX(p);
  m->postScale(sx, sy, px, py);
}
void Matrix_nPostScale2(jlong p, jfloat sx, jfloat sy) {
  MTX(p);
  m->postScale(sx, sy);
}
void Matrix_nPostRotate3(jlong p, jfloat d, jfloat px, jfloat py) {
  MTX(p);
  m->postRotate(d, px, py);
}
void Matrix_nPostRotate1(jlong p, jfloat d) {
  MTX(p);
  m->postRotate(d);
}
void Matrix_nPostSkew4(jlong p, jfloat kx, jfloat ky, jfloat px, jfloat py) {
  MTX(p);
  m->postSkew(kx, ky, px, py);
}
void Matrix_nPostSkew2(jlong p, jfloat kx, jfloat ky) {
  MTX(p);
  m->postSkew(kx, ky);
}
void Matrix_nPostConcat(jlong p, jlong o) {
  MTX(p);
  if (auto* mo = reinterpret_cast<SkMatrix*>(o))
    m->postConcat(*mo);
}
#undef MTX
jboolean Matrix_nInvert(jlong p, jlong inv) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  auto* i = reinterpret_cast<SkMatrix*>(inv);
  return (m != nullptr && i != nullptr && m->invert(i)) ? JNI_TRUE : JNI_FALSE;
}
jboolean Matrix_nIsIdentity(jlong p) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  return (m != nullptr && m->isIdentity()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Matrix_nIsAffine(jlong p) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  return (m != nullptr && !m->hasPerspective()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Matrix_nRectStaysRect(jlong p) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  return (m != nullptr && m->rectStaysRect()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Matrix_nEquals(jlong a, jlong b) {
  auto* ma = reinterpret_cast<SkMatrix*>(a);
  auto* mb = reinterpret_cast<SkMatrix*>(b);
  return (ma != nullptr && mb != nullptr && *ma == *mb) ? JNI_TRUE : JNI_FALSE;
}
jfloat Matrix_nMapRadius(jlong p, jfloat r) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  return m != nullptr ? m->mapRadius(r) : r;
}
// Object-arg variants (normal natives). RectF has float left/top/right/bottom.
void read_rectf(JNIEnv* env, jobject rect, SkRect* out) {
  jclass c = env->GetObjectClass(rect);
  out->fLeft = env->GetFloatField(rect, env->GetFieldID(c, "left", "F"));
  out->fTop = env->GetFloatField(rect, env->GetFieldID(c, "top", "F"));
  out->fRight = env->GetFloatField(rect, env->GetFieldID(c, "right", "F"));
  out->fBottom = env->GetFloatField(rect, env->GetFieldID(c, "bottom", "F"));
}
void write_rectf(JNIEnv* env, jobject rect, const SkRect& r) {
  jclass c = env->GetObjectClass(rect);
  env->SetFloatField(rect, env->GetFieldID(c, "left", "F"), r.fLeft);
  env->SetFloatField(rect, env->GetFieldID(c, "top", "F"), r.fTop);
  env->SetFloatField(rect, env->GetFieldID(c, "right", "F"), r.fRight);
  env->SetFloatField(rect, env->GetFieldID(c, "bottom", "F"), r.fBottom);
}
jboolean Matrix_nMapRect(JNIEnv* env,
                         jclass,
                         jlong p,
                         jobject dst,
                         jobject src) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  if (m == nullptr || dst == nullptr || src == nullptr)
    return JNI_FALSE;
  SkRect s;
  read_rectf(env, src, &s);
  SkRect d;
  const bool rectStays = m->mapRect(&d, s);
  write_rectf(env, dst, d);
  return rectStays ? JNI_TRUE : JNI_FALSE;
}
void Matrix_nMapPoints(JNIEnv* env,
                       jclass,
                       jlong p,
                       jfloatArray dst,
                       jint dstIndex,
                       jfloatArray src,
                       jint srcIndex,
                       jint count,
                       jboolean isPts) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  if (m == nullptr || dst == nullptr || src == nullptr || count <= 0)
    return;
  jfloat* s = env->GetFloatArrayElements(src, nullptr);
  jfloat* d = env->GetFloatArrayElements(dst, nullptr);
  if (s != nullptr && d != nullptr) {
    std::vector<SkPoint> pts(count);
    for (int i = 0; i < count; ++i)
      pts[i] = SkPoint::Make(s[srcIndex + 2 * i], s[srcIndex + 2 * i + 1]);
    if (isPts)
      m->mapPoints(pts.data(), pts.data(), count);
    else
      m->mapVectors(pts.data(), pts.data(), count);
    for (int i = 0; i < count; ++i) {
      d[dstIndex + 2 * i] = pts[i].fX;
      d[dstIndex + 2 * i + 1] = pts[i].fY;
    }
  }
  if (s != nullptr)
    env->ReleaseFloatArrayElements(src, s, JNI_ABORT);
  if (d != nullptr)
    env->ReleaseFloatArrayElements(dst, d, 0);
}
jboolean Matrix_nSetRectToRect(JNIEnv* env,
                               jclass,
                               jlong p,
                               jobject src,
                               jobject dst,
                               jint stf) {
  auto* m = reinterpret_cast<SkMatrix*>(p);
  if (m == nullptr || src == nullptr || dst == nullptr)
    return JNI_FALSE;
  SkRect s, d;
  read_rectf(env, src, &s);
  read_rectf(env, dst, &d);
  return m->setRectToRect(s, d, static_cast<SkMatrix::ScaleToFit>(stf))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean Matrix_nSetPolyToPoly(JNIEnv*,
                               jclass,
                               jlong,
                               jfloatArray,
                               jint,
                               jfloatArray,
                               jint,
                               jint) {
  return JNI_FALSE;  // rarely used; not modeled
}

// ── Shader / gradients (LinearGradient, RadialGradient over SkGradientShader)
// ──── Shader.TileMode: CLAMP=0, REPEAT=1, MIRROR=2 (SkTileMode matches;
// DECAL=3 unused here).
SkTileMode tile_mode(jint m) {
  switch (m) {
    case 1:
      return SkTileMode::kRepeat;
    case 2:
      return SkTileMode::kMirror;
    default:
      return SkTileMode::kClamp;
  }
}
// Decode a ColorLong[] (Android wide-color) to SkColor[]. For the sRGB color
// space (the common case) the ARGB int is packed in the high 32 bits;
// wide-gamut inputs degrade to their sRGB bits (full half-float decode is
// future work).
std::vector<SkColor> decode_colors(JNIEnv* env, jlongArray arr) {
  std::vector<SkColor> out;
  if (arr == nullptr)
    return out;
  const jsize n = env->GetArrayLength(arr);
  std::vector<jlong> cl(static_cast<std::size_t>(n));
  if (n > 0)
    env->GetLongArrayRegion(arr, 0, n, cl.data());
  out.reserve(static_cast<std::size_t>(n));
  for (jsize i = 0; i < n; ++i)
    out.push_back(static_cast<SkColor>(
        static_cast<std::uint32_t>(static_cast<std::uint64_t>(cl[i]) >> 32)));
  return out;
}
std::vector<SkScalar> read_positions(JNIEnv* env, jfloatArray arr) {
  std::vector<SkScalar> pos;
  if (arr == nullptr)
    return pos;
  const jsize n = env->GetArrayLength(arr);
  pos.resize(static_cast<std::size_t>(n));
  if (n > 0)
    env->GetFloatArrayRegion(arr, 0, n, pos.data());
  return pos;
}

// LinearGradient.nativeCreate is an INSTANCE native (JNIEnv*, jobject, ...).
jlong LinearGradient_nativeCreate(JNIEnv* env,
                                  jobject,
                                  jlong matrix,
                                  jfloat x0,
                                  jfloat y0,
                                  jfloat x1,
                                  jfloat y1,
                                  jlongArray colorsArr,
                                  jfloatArray posArr,
                                  jint tileMode,
                                  jlong /*colorSpaceHandle*/) {
  const std::vector<SkColor> colors = decode_colors(env, colorsArr);
  if (colors.size() < 2)
    return 0;
  const std::vector<SkScalar> pos = read_positions(env, posArr);
  const SkPoint pts[2] = {{x0, y0}, {x1, y1}};
  sk_sp<SkShader> sh = SkGradientShader::MakeLinear(
      pts, colors.data(), pos.empty() ? nullptr : pos.data(),
      static_cast<int>(colors.size()), tile_mode(tileMode), 0,
      reinterpret_cast<const SkMatrix*>(matrix));
  return reinterpret_cast<jlong>(sh.release());
}

// BitmapShader.nativeCreate is a STATIC native: an image shader over the
// bitmap's pixels, tiled per axis. AdaptiveIconDrawable masks its layers
// through one of these. filterFromPaint picks bilinear vs nearest sampling;
// isDirectSampled is a HWUI texture-atlas hint a4l doesn't need.
jlong BitmapShader_nativeCreate(JNIEnv*,
                                jclass,
                                jlong matrix,
                                jlong bitmapHandle,
                                jint tileX,
                                jint tileY,
                                jboolean filter,
                                jboolean /*isDirectSampled*/) {
  auto* b = reinterpret_cast<AclBitmap*>(bitmapHandle);
  if (b == nullptr)
    return 0;
  const SkSamplingOptions sampling(filter ? SkFilterMode::kLinear
                                          : SkFilterMode::kNearest);
  sk_sp<SkShader> sh =
      b->bitmap.makeShader(tile_mode(tileX), tile_mode(tileY), sampling,
                           reinterpret_cast<const SkMatrix*>(matrix));
  return reinterpret_cast<jlong>(sh.release());
}

// RadialGradient.nativeCreate is a STATIC native (JNIEnv*, jclass, ...).
// Two-point conical covers both the simple radial (startRadius 0, start==end)
// and the general case.
jlong RadialGradient_nativeCreate(JNIEnv* env,
                                  jclass,
                                  jlong matrix,
                                  jfloat sx,
                                  jfloat sy,
                                  jfloat sr,
                                  jfloat ex,
                                  jfloat ey,
                                  jfloat er,
                                  jlongArray colorsArr,
                                  jfloatArray posArr,
                                  jint tileMode,
                                  jlong /*colorSpaceHandle*/) {
  const std::vector<SkColor> colors = decode_colors(env, colorsArr);
  if (colors.size() < 2)
    return 0;
  const std::vector<SkScalar> pos = read_positions(env, posArr);
  sk_sp<SkShader> sh = SkGradientShader::MakeTwoPointConical(
      {sx, sy}, sr, {ex, ey}, er, colors.data(),
      pos.empty() ? nullptr : pos.data(), static_cast<int>(colors.size()),
      tile_mode(tileMode), 0, reinterpret_cast<const SkMatrix*>(matrix));
  return reinterpret_cast<jlong>(sh.release());
}

// SweepGradient.nativeCreate is a STATIC native. The colors run clockwise from
// the positive x axis around (x, y), as SkGradientShader::MakeSweep lays them.
jlong SweepGradient_nativeCreate(JNIEnv* env,
                                 jclass,
                                 jlong matrix,
                                 jfloat x,
                                 jfloat y,
                                 jlongArray colorsArr,
                                 jfloatArray posArr,
                                 jlong /*colorSpaceHandle*/) {
  const std::vector<SkColor> colors = decode_colors(env, colorsArr);
  if (colors.size() < 2)
    return 0;
  std::vector<SkScalar> pos = read_positions(env, posArr);
  // Skia reads one position per color.
  if (pos.size() != colors.size())
    pos.clear();
  sk_sp<SkShader> sh = SkGradientShader::MakeSweep(
      x, y, colors.data(), pos.empty() ? nullptr : pos.data(),
      static_cast<int>(colors.size()), 0,
      reinterpret_cast<const SkMatrix*>(matrix));
  return reinterpret_cast<jlong>(sh.release());
}

// ComposeShader.nativeCreate(matrix, shaderA, shaderB, mode): the two shaders
// blended, A as the destination and B as the source, which is the order
// ComposeShader documents. The mode is a PorterDuff or BlendMode ordinal, the
// same numbers as SkBlendMode.
jlong ComposeShader_nativeCreate(JNIEnv*,
                                 jclass,
                                 jlong matrix,
                                 jlong shader_a,
                                 jlong shader_b,
                                 jint blendmode) {
  auto* a = reinterpret_cast<SkShader*>(shader_a);
  auto* b = reinterpret_cast<SkShader*>(shader_b);
  if (a == nullptr || b == nullptr)
    return 0;
  const SkBlendMode mode =
      (blendmode >= 0 && blendmode <= static_cast<jint>(SkBlendMode::kLastMode))
          ? static_cast<SkBlendMode>(blendmode)
          : SkBlendMode::kSrcOver;
  sk_sp<SkShader> sh = SkShaders::Blend(mode, sk_ref_sp(a), sk_ref_sp(b));
  if (sh != nullptr && matrix != 0)
    sh = sh->makeWithLocalMatrix(*reinterpret_cast<const SkMatrix*>(matrix));
  return reinterpret_cast<jlong>(sh.release());
}

jlong Shader_nativeGetFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_shader);
}

// ── RenderNode (hwui display-list node) — state-tracking shim over
// AclRenderNode ── nCreate/nGetNativeFinalizer + the object/matrix/animator ops
// are NORMAL (env,jclass); all the geometry/transform get/set are
// @CriticalNative (handle-only).
AclRenderNode* rnode(jlong h) {
  return reinterpret_cast<AclRenderNode*>(h);
}

// Profiling bucket for a non-optimal path (ADR-4 hwui-drop RenderNode shim):
// how many RenderNodes the framework created. Read via acl_graphics_profile()
// to prioritize which non-optimal paths (if any) get hit hot enough to warrant
// a real implementation.
std::atomic<std::uint64_t> g_rn_nodes{0};

bool gate_check_on();  // ACL_IDLE_GATE_CHECK; defined with the check

jlong RenderNode_nCreate(JNIEnv* env, jclass, jstring name) {
  g_rn_nodes.fetch_add(1, std::memory_order_relaxed);
  auto* n = new AclRenderNode();
  // a4l's top-level present node: its RecordingCanvas draws immediately onto
  // the GPU SkCanvas.
  if (name != nullptr) {
    const char* s = env->GetStringUTFChars(name, nullptr);
    if (s != nullptr) {
      if (std::strcmp(s, "acl$present$root") == 0)
        n->is_present_root = true;
      if (gate_check_on())
        n->check_name = s;
      env->ReleaseStringUTFChars(name, s);
    }
  }
  return reinterpret_cast<jlong>(n);
}
jlong RenderNode_nGetNativeFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_rendernode);
}
void RenderNode_nOutput(JNIEnv*, jclass, jlong) {}
jint RenderNode_nGetUsageSize(JNIEnv*, jclass, jlong) {
  return 0;
}
jint RenderNode_nGetAllocatedSize(JNIEnv*, jclass, jlong) {
  return 0;
}
void RenderNode_nRequestPositionUpdates(JNIEnv*, jclass, jlong, jobject) {}
void RenderNode_nAddAnimator(JNIEnv*, jclass, jlong, jlong) {}
void RenderNode_nEndAllAnimators(JNIEnv*, jclass, jlong) {}
void RenderNode_nForceEndAnimators(JNIEnv*, jclass, jlong) {}

// ── Scene-change generation counter (damage/dirty foundation)
// ────────────────────────────────── A monotonically increasing count bumped
// whenever something that affects the rendered frame changes: a RenderNode
// property, a re-record (nFinishRecording), or a produced texture frame. It
// lets the present loop tell an unchanged (idle) scene from a changed one — the
// prerequisite for skipping redundant redraws. Exposed to the runtime via
// dlsym. Only bumps on an ACTUAL change (the setters compare first), so
// re-setting a property to its current value doesn't dirty the frame.
std::atomic<std::uint64_t> g_scene_gen{0};

// ACL_IDLE_GATE_CHECK: the runtime draws every frame, and marks each one the
// idle gate would have skipped (acl_graphics_gate_check_mark). The render of
// each frame is hashed (acl_graphics_gate_check_rendered): a frame the gate
// would have skipped that differs from the one before is a change the gate did
// not see. It is logged with the views that recorded again in that frame,
// which is where to look for the change. A value that is a path (it has a /)
// also names a file the reports are added to, to collect them over many runs.
bool gate_check_on() {
  static const bool on = std::getenv("ACL_IDLE_GATE_CHECK") != nullptr;
  return on;
}
void gate_check_report(const char* fmt, ...) {
  static const char* const value = std::getenv("ACL_IDLE_GATE_CHECK");
  static const char* const path =
      value != nullptr && std::strchr(value, '/') != nullptr ? value : nullptr;
  char line[2048];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  std::fprintf(stderr, "[acl.gfx] gate-check: %s\n", line);
  if (path != nullptr) {
    if (FILE* f = std::fopen(path, "a")) {
      std::fprintf(f, "%d %s\n", static_cast<int>(getpid()), line);
      std::fclose(f);
    }
  }
}
std::mutex g_check_mu;
// The views recorded again in the frame being drawn (UI thread), and those of
// the frame handed to render with what the gate would have done with it.
std::vector<std::string> g_check_recorded;
struct GateCheckFrame {
  bool would_skip = false;
  std::vector<std::string> recorded;
};
GateCheckFrame g_check_pending;

void gate_check_note_recorded(const AclRenderNode& n) {
  if (!gate_check_on() || n.is_present_root)
    return;
  std::lock_guard<std::mutex> lock(g_check_mu);
  if (g_check_recorded.size() < 256)
    g_check_recorded.push_back(n.check_name.empty() ? "?" : n.check_name);
}
inline void bump_scene() {
  g_scene_gen.fetch_add(1, std::memory_order_relaxed);
}
extern "C" std::uint64_t acl_graphics_scene_generation() {
  return g_scene_gen.load(std::memory_order_relaxed);
}

// @CriticalNative (handle-only). Macros for the uniform get/set forms; setters
// bump the scene generation only when the value actually changes (so an idle
// frame that re-sets the same values is not counted dirty).
#define RN_SETF(fn, field)         \
  jboolean fn(jlong h, jfloat v) { \
    auto* n = rnode(h);            \
    if (n && n->field != v) {      \
      n->field = v;                \
      bump_scene();                \
    }                              \
    return JNI_TRUE;               \
  }
#define RN_GETF(fn, field)      \
  jfloat fn(jlong h) {          \
    auto* n = rnode(h);         \
    return n ? n->field : 0.0f; \
  }
#define RN_SETI(fn, field)       \
  jboolean fn(jlong h, jint v) { \
    auto* n = rnode(h);          \
    if (n && n->field != v) {    \
      n->field = v;              \
      bump_scene();              \
    }                            \
    return JNI_TRUE;             \
  }
#define RN_GETI(fn, field)   \
  jint fn(jlong h) {         \
    auto* n = rnode(h);      \
    return n ? n->field : 0; \
  }
#define RN_SETB(fn, field)           \
  jboolean fn(jlong h, jboolean v) { \
    auto* n = rnode(h);              \
    const bool b = (v != JNI_FALSE); \
    if (n && n->field != b) {        \
      n->field = b;                  \
      bump_scene();                  \
    }                                \
    return JNI_TRUE;                 \
  }
#define RN_GETB(fn, field)                         \
  jboolean fn(jlong h) {                           \
    auto* n = rnode(h);                            \
    return (n && n->field) ? JNI_TRUE : JNI_FALSE; \
  }
#define RN_NOPB(fn)    \
  jboolean fn(jlong) { \
    return JNI_TRUE;   \
  }

// nDiscardDisplayList: framework frees the node's recorded content — drop the
// picture so the next hasDisplayList()/nIsValid reports "empty" and
// View.updateDisplayListIfDirty() re-records.
void RenderNode_nDiscardDisplayList(jlong node) {
  if (auto* n = reinterpret_cast<AclRenderNode*>(node)) {
    n->discard_content();
  }
}
// RenderNode.hasDisplayList() -> nIsValid. This MUST be false until the node
// has actually recorded a display list (endRecording -> nFinishRecording sets
// picture): View.updateDisplayListIfDirty() only records when hasDisplayList()
// is false, so a blanket TRUE makes Compose/Views never record (drawRenderNode
// then replays an empty node -> blank). present-root is always "valid" (it
// draws immediately onto the GPU canvas and is never recorded into a picture).
// When set, non-root nodes report "no display list" so
// View.updateDisplayListIfDirty() re-records them every frame. The
// draw_rendernode drawable fix makes the MAIN content's settled layers resolve
// correctly, but an OVERLAY (Dialog/Popup) is a SEPARATE composition whose
// recomposer a4l doesn't drive, so its children never re-record after the
// initial (empty) compose and stay blank. jvm_vm sets this only around the
// overlay pass to force those layers fresh each frame (the main content, drawn
// with the flag off, keeps its cache + the drawable fix).
std::atomic<int> g_force_record{0};
extern "C" void acl_graphics_set_force_record(int on) {
  g_force_record.store(on, std::memory_order_relaxed);
}
// Mark (or unmark) a RenderNode as the video SurfaceView hole: the walk clears
// its rect to transparent so the video wl_subsurface below the ARGB toplevel
// shows through. `node` is an AclRenderNode* (the SurfaceView's
// View.mRenderNode native handle). No-op on a null/zero handle.
// Whether a hole has been punched at all, by a node's flag or by
// Canvas.punchHole. Until one has, a compositing layer has none to look for.
std::atomic<bool> g_holes_punched{false};
extern "C" void acl_graphics_set_punch_hole(jlong node, int on) {
  if (auto* n = rnode(node)) {
    n->punch_hole = (on != 0);
    if (on != 0)
      g_holes_punched.store(true, std::memory_order_relaxed);
  }
}
// Present frame epoch — bumped once per frame (acl_graphics_frame_tick, before
// View.draw). Under force_record, a node is reported invalid (re-record) only
// until its force_epoch reaches the current epoch, i.e. exactly once per frame;
// see AclRenderNode::force_epoch.
std::atomic<std::uint64_t> g_frame_epoch{1};
extern "C" void acl_gpu_shader_cache_stats(std::uint64_t* loads,
                                           std::uint64_t* hits,
                                           std::uint64_t* stores,
                                           std::uint64_t* store_bytes,
                                           std::uint64_t* pipeline_saves);
// The frame just drawn goes to render; `would_skip`: the idle gate would have
// skipped it.
extern "C" void acl_graphics_gate_check_mark(int would_skip) {
  if (!gate_check_on())
    return;
  std::lock_guard<std::mutex> lock(g_check_mu);
  g_check_pending.would_skip = would_skip != 0;
  g_check_pending.recorded.swap(g_check_recorded);
  g_check_recorded.clear();
}

// The frame marked last has rendered, and `hash` is a hash of its pixels.
// Render side (the render thread under deferred present).
extern "C" void acl_graphics_gate_check_rendered(std::uint64_t hash) {
  if (!gate_check_on())
    return;
  static std::uint64_t prev = 0, frames = 0, skippable = 0, missed = 0;
  static int logged = 0;
  GateCheckFrame f;
  {
    std::lock_guard<std::mutex> lock(g_check_mu);
    f = std::move(g_check_pending);
    g_check_pending = GateCheckFrame{};
  }
  const bool changed = prev != 0 && hash != prev;
  prev = hash;
  ++frames;
  if (f.would_skip) {
    ++skippable;
    if (changed) {
      ++missed;
      if (logged < 40) {
        ++logged;
        std::map<std::string, int> counts;
        for (const std::string& name : f.recorded)
          ++counts[name];
        std::string views;
        int shown = 0;
        for (const auto& [name, count] : counts) {
          if (shown++ == 8) {
            views += ", ...";
            break;
          }
          views += (views.empty() ? "" : ", ") + name;
          if (count > 1)
            views += " x" + std::to_string(count);
        }
        gate_check_report(
            "frame %llu changed but would have been skipped; recorded "
            "again: %s",
            static_cast<unsigned long long>(frames),
            views.empty() ? "nothing" : views.c_str());
      }
    }
  }
  if (frames % 120 == 0) {
    gate_check_report(
        "120 frames: %llu would have been skipped, %llu of them changed",
        static_cast<unsigned long long>(skippable),
        static_cast<unsigned long long>(missed));
    skippable = missed = 0;
  }
}

extern "C" void acl_graphics_frame_tick() {
  const std::uint64_t frame =
      g_frame_epoch.fetch_add(1, std::memory_order_relaxed) + 1;
  // ACL_FRAME_STATS: every 120 frames, what bitmap draws copied and what the
  // GPU compiled, beside the runtime's frame-stats and jank-stats lines.
  static const bool stats = std::getenv("ACL_FRAME_STATS") != nullptr;
  if (!stats || frame % 120 != 0)
    return;
  std::uint64_t loads = 0, hits = 0, stores = 0, store_bytes = 0, saves = 0;
  acl_gpu_shader_cache_stats(&loads, &hits, &stores, &store_bytes, &saves);
  const std::uint64_t images = g_bitmap_images.exchange(0);
  const std::uint64_t copies = g_bitmap_copies.exchange(0);
  const std::uint64_t bytes = g_bitmap_copy_bytes.exchange(0);
  std::fprintf(stderr,
               "[acl.gfx] gfx-stats: 120 frames: %llu bitmap images, %llu "
               "copied (%.1f MB); since start %llu programs compiled "
               "(%.1f KB), %llu of %llu cache loads found, pipeline cache "
               "saved %llu times\n",
               static_cast<unsigned long long>(images),
               static_cast<unsigned long long>(copies), bytes / 1048576.0,
               static_cast<unsigned long long>(stores), store_bytes / 1024.0,
               static_cast<unsigned long long>(hits),
               static_cast<unsigned long long>(loads),
               static_cast<unsigned long long>(saves));
}
// Safety fallback: ACL_FORCE_ONESHOT=0 restores the old force_record behavior
// (report invalid on EVERY visit). That is exponential (a node re-records once
// per draw path, not once per frame: measured ~313k finishRecording / one frame
// on a list, ~0.9s), so the default is one re-record per frame. Kept as an
// escape hatch should an app depend on the per-visit re-record for some reason.
static const bool g_force_oneshot = [] {
  const char* v = std::getenv("ACL_FORCE_ONESHOT");
  return v == nullptr || v[0] != '0';
}();
jboolean RenderNode_nIsValid(jlong node) {
  auto* n = reinterpret_cast<AclRenderNode*>(node);
  if (n == nullptr)
    return JNI_FALSE;
  // force_record: invalid until this node has re-recorded THIS frame, then
  // valid (cached) for the rest of the frame. One re-record per node per frame
  // — not one per visit (which explodes exponentially because immediate-mode
  // drawing reaches each node via multiple paths).
  if (g_force_record.load(std::memory_order_relaxed) && !n->is_present_root &&
      (!g_force_oneshot ||
       n->force_epoch != g_frame_epoch.load(std::memory_order_relaxed)))
    return JNI_FALSE;
  if (n->is_present_root)
    return JNI_TRUE;
  const std::shared_ptr<const NodeContent> content = n->content();
  // Recorded under force_record, with frozen copies of its children: recorded
  // again once, now with the live ones, after force_record ends. Not while it
  // lasts: every recording then holds frozen copies, and the node just
  // recorded this frame would be out of date at once. View.draw falls back to
  // drawing such a node's children itself, which records each of them again,
  // so the count doubled with each level of nesting (131k recordings a frame
  // for a 30-view window twelve deep; 30 s frames in Waze).
  if (content->frozen_children &&
      !g_force_record.load(std::memory_order_relaxed))
    return JNI_FALSE;
  // A view that drew nothing has a display list all the same, as on Android.
  // Told that it had none, View.draw drew the view into its parent's recording
  // instead: nothing, and what the view drew later was not looked for there.
  // YouTube's seek bar draws nothing until it is laid out, and never showed.
  return content->recorded ? JNI_TRUE : JNI_FALSE;
}
// The node's own transform: translation, then rotation and scale about the
// pivot. It leaves out the position (left/top), as RenderNode.getMatrix does,
// and is built in the order apply_view_transform draws with, so a view is
// hit-tested where it is drawn. View.getMatrix, hasIdentityMatrix and the
// inverse come from here: ViewGroup uses them to map a touch into a child that
// was moved with translationX/Y, scaled or rotated.
SkMatrix node_property_matrix(const AclRenderNode* n) {
  SkMatrix m = SkMatrix::I();
  if (n == nullptr)
    return m;
  m.preTranslate(n->translationX, n->translationY);
  if (n->scaleX != 1.0f || n->scaleY != 1.0f || n->rotation != 0.0f) {
    const float w = static_cast<float>(n->right - n->left);
    const float h = static_cast<float>(n->bottom - n->top);
    const float px = n->pivotExplicit ? n->pivotX : w * 0.5f;
    const float py = n->pivotExplicit ? n->pivotY : h * 0.5f;
    m.preTranslate(px, py);
    if (n->rotation != 0.0f)
      m.preRotate(n->rotation);
    m.preScale(n->scaleX, n->scaleY);
    m.preTranslate(-px, -py);
  }
  return m;
}
void RenderNode_nGetTransformMatrix(jlong h, jlong m) {
  if (auto* mat = reinterpret_cast<SkMatrix*>(m))
    *mat = node_property_matrix(rnode(h));
}
void RenderNode_nGetInverseTransformMatrix(jlong h, jlong m) {
  auto* mat = reinterpret_cast<SkMatrix*>(m);
  if (mat == nullptr)
    return;
  // A scale of 0 has no inverse; identity then, as before.
  if (!node_property_matrix(rnode(h)).invert(mat))
    mat->reset();
}
jboolean RenderNode_nHasIdentityMatrix(jlong h) {
  return node_property_matrix(rnode(h)).isIdentity() ? JNI_TRUE : JNI_FALSE;
}
jboolean RenderNode_nOffsetTopAndBottom(jlong h, jint off) {
  auto* n = rnode(h);
  if (n && off != 0) {
    n->top += off;
    n->bottom += off;
    bump_scene();
  }
  return JNI_TRUE;
}
jboolean RenderNode_nOffsetLeftAndRight(jlong h, jint off) {
  auto* n = rnode(h);
  if (n && off != 0) {
    n->left += off;
    n->right += off;
    bump_scene();
  }
  return JNI_TRUE;
}
jboolean RenderNode_nSetLeftTopRightBottom(jlong h,
                                           jint l,
                                           jint t,
                                           jint r,
                                           jint b) {
  auto* n = rnode(h);
  if (n && (n->left != l || n->top != t || n->right != r || n->bottom != b)) {
    n->left = l;
    n->top = t;
    n->right = r;
    n->bottom = b;
    bump_scene();
  }
  return JNI_TRUE;
}
RN_SETI(RenderNode_nSetLeft, left)
RN_SETI(RenderNode_nSetTop, top)
RN_SETI(RenderNode_nSetRight, right)
RN_SETI(RenderNode_nSetBottom, bottom)
RN_GETI(RenderNode_nGetLeft, left)
RN_GETI(RenderNode_nGetTop, top)
RN_GETI(RenderNode_nGetRight, right)
RN_GETI(RenderNode_nGetBottom, bottom)
jint RenderNode_nGetWidth(jlong h) {
  auto* n = rnode(h);
  return n ? n->right - n->left : 0;
}
jint RenderNode_nGetHeight(jlong h) {
  auto* n = rnode(h);
  return n ? n->bottom - n->top : 0;
}
RN_SETF(RenderNode_nSetCameraDistance, cameraDistance)
RN_GETF(RenderNode_nGetCameraDistance, cameraDistance)
jboolean RenderNode_nSetPivotX(jlong h, jfloat v) {
  auto* n = rnode(h);
  if (n) {
    n->pivotX = v;
    n->pivotExplicit = true;
  }
  return JNI_TRUE;
}
jboolean RenderNode_nSetPivotY(jlong h, jfloat v) {
  auto* n = rnode(h);
  if (n) {
    n->pivotY = v;
    n->pivotExplicit = true;
  }
  return JNI_TRUE;
}
jboolean RenderNode_nResetPivot(jlong h) {
  auto* n = rnode(h);
  if (n)
    n->pivotExplicit = false;
  return JNI_TRUE;
}
RN_GETF(RenderNode_nGetPivotX, pivotX)
RN_GETF(RenderNode_nGetPivotY, pivotY)
jboolean RenderNode_nIsPivotExplicitlySet(jlong h) {
  auto* n = rnode(h);
  return (n && n->pivotExplicit) ? JNI_TRUE : JNI_FALSE;
}
RN_SETI(RenderNode_nSetLayerType, layerType)
RN_GETI(RenderNode_nGetLayerType, layerType)
// The paint a compositing layer is drawn with. No paint: opaque, source-over,
// no filter.
jboolean RenderNode_nSetLayerPaint(jlong h, jlong paint) {
  auto* n = rnode(h);
  if (n == nullptr)
    return JNI_TRUE;
  const auto* ap = reinterpret_cast<const AclPaint*>(paint);
  const int alpha = ap != nullptr ? ap->paint.getAlpha() : 255;
  const SkBlendMode blend =
      ap != nullptr ? ap->paint.getBlendMode_or(SkBlendMode::kSrcOver)
                    : SkBlendMode::kSrcOver;
  sk_sp<SkColorFilter> filter =
      ap != nullptr ? ap->paint.refColorFilter() : nullptr;
  if (n->layerAlpha != alpha || n->layerBlend != blend ||
      n->layer_color_filter() != filter) {
    n->layerAlpha = alpha;
    n->layerBlend = blend;
    n->set_layer_color_filter(std::move(filter));
    bump_scene();
  }
  return JNI_TRUE;
}
RN_SETB(RenderNode_nSetClipToBounds, clipToBounds)
RN_GETB(RenderNode_nGetClipToBounds, clipToBounds)
jboolean RenderNode_nSetClipBounds(jlong, jint, jint, jint, jint) {
  return JNI_TRUE;
}
RN_NOPB(RenderNode_nSetClipBoundsEmpty)
RN_NOPB(RenderNode_nSetProjectBackwards)
RN_NOPB(RenderNode_nSetProjectionReceiver)
jboolean RenderNode_nSetOutlineRoundRect(jlong node,
                                         jint l,
                                         jint t,
                                         jint r,
                                         jint b,
                                         jfloat radius,
                                         jfloat /*alpha*/) {
  if (auto* n = rnode(node)) {
    n->outline_kind = AclRenderNode::OutlineKind::RoundRect;
    n->outline_rect =
        SkRect::MakeLTRB(static_cast<float>(l), static_cast<float>(t),
                         static_cast<float>(r), static_cast<float>(b));
    n->outline_radius = radius;
    n->outline_path.reset();
  }
  return JNI_TRUE;
}
jboolean RenderNode_nSetOutlinePath(jlong node, jlong path, jfloat /*alpha*/) {
  auto* n = rnode(node);
  auto* p = reinterpret_cast<SkPath*>(path);
  if (n != nullptr && p != nullptr) {
    n->outline_kind = AclRenderNode::OutlineKind::Path;
    n->outline_path =
        *p;  // copy: the app may mutate/free its Path after setting the outline
  }
  return JNI_TRUE;
}
// setOutlineEmpty (outline present but empty) / setOutlineNone (no outline) —
// both clear any clip.
jboolean RenderNode_nSetOutlineEmpty(jlong node) {
  if (auto* n = rnode(node)) {
    n->outline_kind = AclRenderNode::OutlineKind::None;
    n->outline_path.reset();
  }
  return JNI_TRUE;
}
jboolean RenderNode_nSetOutlineNone(jlong node) {
  if (auto* n = rnode(node)) {
    n->outline_kind = AclRenderNode::OutlineKind::None;
    n->outline_path.reset();
  }
  return JNI_TRUE;
}
RN_NOPB(RenderNode_nClearStretch)
jboolean RenderNode_nStretch(jlong, jfloat, jfloat, jfloat, jfloat) {
  return JNI_TRUE;
}
jboolean RenderNode_nHasShadow(jlong) {
  return JNI_FALSE;
}
RN_SETI(RenderNode_nSetSpotShadowColor, spotShadowColor)
RN_SETI(RenderNode_nSetAmbientShadowColor, ambientShadowColor)
RN_GETI(RenderNode_nGetSpotShadowColor, spotShadowColor)
RN_GETI(RenderNode_nGetAmbientShadowColor, ambientShadowColor)
RN_SETB(RenderNode_nSetClipToOutline, clipToOutline)
RN_GETB(RenderNode_nGetClipToOutline, clipToOutline)
jboolean RenderNode_nSetRevealClip(jlong, jboolean, jfloat, jfloat, jfloat) {
  return JNI_TRUE;
}
RN_SETF(RenderNode_nSetAlpha, alpha)
RN_GETF(RenderNode_nGetAlpha, alpha)
jboolean RenderNode_nSetRenderEffect(jlong node, jlong effect) {
  if (auto* n = rnode(node)) {
    n->render_effect = sk_ref_sp(
        reinterpret_cast<SkImageFilter*>(effect));  // may be null (cleared)
    bump_scene();
  }
  return JNI_TRUE;
}
RN_SETB(RenderNode_nSetHasOverlappingRendering, hasOverlappingRendering)
RN_GETB(RenderNode_nHasOverlappingRendering, hasOverlappingRendering)
void RenderNode_nSetUsageHint(jlong, jint) {}
RN_SETF(RenderNode_nSetElevation, elevation)
RN_GETF(RenderNode_nGetElevation, elevation)
RN_SETF(RenderNode_nSetTranslationX, translationX)
RN_SETF(RenderNode_nSetTranslationY, translationY)
RN_SETF(RenderNode_nSetTranslationZ, translationZ)
RN_GETF(RenderNode_nGetTranslationX, translationX)
RN_GETF(RenderNode_nGetTranslationY, translationY)
RN_GETF(RenderNode_nGetTranslationZ, translationZ)
RN_SETF(RenderNode_nSetRotation, rotation)
RN_SETF(RenderNode_nSetRotationX, rotationX)
RN_SETF(RenderNode_nSetRotationY, rotationY)
RN_GETF(RenderNode_nGetRotation, rotation)
RN_GETF(RenderNode_nGetRotationX, rotationX)
RN_GETF(RenderNode_nGetRotationY, rotationY)
RN_SETF(RenderNode_nSetScaleX, scaleX)
RN_SETF(RenderNode_nSetScaleY, scaleY)
RN_GETF(RenderNode_nGetScaleX, scaleX)
RN_GETF(RenderNode_nGetScaleY, scaleY)
jboolean RenderNode_nSetStaticMatrix(jlong, jlong) {
  return JNI_TRUE;
}
jboolean RenderNode_nSetAnimationMatrix(jlong, jlong) {
  return JNI_TRUE;
}
jboolean RenderNode_nGetAnimationMatrix(jlong, jlong) {
  return JNI_FALSE;
}
RN_SETB(RenderNode_nSetAllowForceDark, allowForceDark)
RN_GETB(RenderNode_nGetAllowForceDark, allowForceDark)
jlong RenderNode_nGetUniqueId(jlong h) {
  return h;
}
#undef RN_SETF
#undef RN_GETF
#undef RN_SETI
#undef RN_GETI
#undef RN_SETB
#undef RN_GETB
#undef RN_NOPB

// ── Paint
// ─────────────────────────────────────────────────────────────────────
jlong Paint_nInit(JNIEnv*, jclass) {
  auto* ap = new AclPaint();
  ap->font.setTypeface(default_typeface());
  ap->font.setSize(
      16.0f);  // framework default is ~16px; overridden by nSetTextSize
  return reinterpret_cast<jlong>(ap);
}
// Paint(Paint) copy ctor — new AclPaint copied from the source (SkPaint +
// SkFont copy).
jlong Paint_nInitWithPaint(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<AclPaint*>(src);
  return reinterpret_cast<jlong>(s != nullptr ? new AclPaint(*s)
                                              : new AclPaint());
}
// Paint.set(Paint): copy src into dst.
void Paint_nSet(jlong dst, jlong src) {
  auto* d = reinterpret_cast<AclPaint*>(dst);
  auto* s = reinterpret_cast<AclPaint*>(src);
  if (d != nullptr && s != nullptr)
    *d = *s;
}
// Mechanical SkPaint/SkFont getters+setters (all @CriticalNative —
// handle-only). Batched so Material/TextView construction and text layout
// resolve without one-off UnsatisfiedLinks.
#define ACLP(ptr) auto* ap = reinterpret_cast<AclPaint*>(ptr)
jfloat Paint_nGetTextSize(jlong p) {
  ACLP(p);
  return ap ? ap->font.getSize() : 0;
}
jint Paint_nGetStyle(jlong p) {
  ACLP(p);
  return ap ? static_cast<jint>(ap->paint.getStyle()) : 0;
}
jint Paint_nGetStrokeCap(jlong p) {
  ACLP(p);
  return ap ? static_cast<jint>(ap->paint.getStrokeCap()) : 0;
}
jint Paint_nGetStrokeJoin(jlong p) {
  ACLP(p);
  return ap ? static_cast<jint>(ap->paint.getStrokeJoin()) : 0;
}
void Paint_nSetStrokeJoin(jlong p, jint j) {
  ACLP(p);
  if (ap)
    ap->paint.setStrokeJoin(static_cast<SkPaint::Join>(j));
}
jfloat Paint_nGetStrokeMiter(jlong p) {
  ACLP(p);
  return ap ? ap->paint.getStrokeMiter() : 0;
}
jfloat Paint_nGetStrokeWidth(jlong p) {
  ACLP(p);
  return ap ? ap->paint.getStrokeWidth() : 0;
}
void Paint_nSetStrokeMiter(jlong p, jfloat m) {
  ACLP(p);
  if (ap)
    ap->paint.setStrokeMiter(m);
}
void Paint_nSetAlpha(jlong p, jint a) {
  ACLP(p);
  if (ap)
    ap->paint.setAlpha(static_cast<U8CPU>(a));
}
jfloat Paint_nGetTextScaleX(jlong p) {
  ACLP(p);
  return ap ? ap->font.getScaleX() : 1;
}
void Paint_nSetTextScaleX(jlong p, jfloat s) {
  ACLP(p);
  if (ap)
    ap->font.setScaleX(s);
}
jfloat Paint_nGetTextSkewX(jlong p) {
  ACLP(p);
  return ap ? ap->font.getSkewX() : 0;
}
void Paint_nSetTextSkewX(jlong p, jfloat s) {
  ACLP(p);
  if (ap)
    ap->font.setSkewX(s);
}
// A foreign typeface here would not crash until Skia shaped text with it, far
// from the cause, so fall back to the bundled default rather than storing an
// unvalidated pointer in the Paint.
void Paint_nSetTypeface(jlong p, jlong tf) {
  ACLP(p);
  if (!ap)
    return;
  auto* t = handle_checked<SkTypeface>(tf, HandleKind::kTypeface,
                                       "Paint.nSetTypeface");
  ap->font.setTypeface(t != nullptr ? sk_ref_sp(t) : default_typeface());
}
jint Paint_nGetTextAlign(jlong p) {
  ACLP(p);
  return ap ? ap->textAlign : 0;
}
void Paint_nSetTextAlign(jlong p, jint a) {
  ACLP(p);
  if (ap)
    ap->textAlign = a;
}
jfloat Paint_nGetLetterSpacing(jlong p) {
  ACLP(p);
  return ap ? ap->letterSpacing : 0;
}
void Paint_nSetLetterSpacing(jlong p, jfloat s) {
  ACLP(p);
  if (ap)
    ap->letterSpacing = s;
}
// Filters/effects a4l doesn't model yet: color filter is applied
// (SkColorFilter*), the rest are accepted and ignored. The (JJ)J setters return
// the incoming handle (Java stores it).
jlong Paint_nSetColorFilter(jlong p, jlong cf) {
  ACLP(p);
  if (ap)
    ap->paint.setColorFilter(sk_ref_sp(reinterpret_cast<SkColorFilter*>(cf)));
  return cf;
}

// android.graphics.ColorFilter / BlendModeColorFilter: a tint (color + blend
// mode) applied to a Paint — pervasive (drawable/icon tinting).
// native_CreateBlendModeFilter → SkColorFilters::Blend; the ColorFilter
// finalizer unrefs the SkColorFilter (its NativeAllocationRegistry needs it).
void free_colorfilter(void* p) {
  SkSafeUnref(reinterpret_cast<SkColorFilter*>(p));
}
jlong ColorFilter_nativeGetFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_colorfilter);
}
jlong BlendModeColorFilter_native_Create(JNIEnv*,
                                         jclass,
                                         jint color,
                                         jint blendmode) {
  const SkBlendMode mode =
      (blendmode >= 0 && blendmode <= static_cast<jint>(SkBlendMode::kLastMode))
          ? static_cast<SkBlendMode>(blendmode)
          : SkBlendMode::kSrcOver;
  sk_sp<SkColorFilter> cf =
      SkColorFilters::Blend(static_cast<SkColor>(color), mode);
  return reinterpret_cast<jlong>(
      cf.release());  // may be null (no-op blend); Java tolerates it
}
// android.graphics.LightingColorFilter(mul, add): dst = src*mul + add (per-RGB,
// alpha unchanged) — the standard tint used by Material drawable/icon tinting.
// Maps to Skia's lighting color filter. (This Skia pin predates
// SkColorFilters::Lighting; MakeLightingFilter is the equivalent older API.)
// Missing before, so any view that tinted with it threw UnsatisfiedLinkError
// mid-dispatchDraw, which aborted the view walk and left only the window
// background painted (apps went "full white").
jlong LightingColorFilter_native_Create(JNIEnv*, jclass, jint mul, jint add) {
  sk_sp<SkColorFilter> cf = SkColorMatrixFilter::MakeLightingFilter(
      static_cast<SkColor>(mul), static_cast<SkColor>(add));
  return reinterpret_cast<jlong>(
      cf.release());  // may be null; Java (ColorFilter) tolerates it
}
// ColorMatrixColorFilter.nativeColorMatrixFilter(float[20]): a 4x5 matrix,
// row by row. Android gives the fifth column, the translation, on the 0..255
// scale of a color component; Skia takes it on 0..1.
jlong ColorMatrixColorFilter_nativeCreate(JNIEnv* env,
                                          jclass,
                                          jfloatArray array) {
  if (array == nullptr || env->GetArrayLength(array) < 20)
    return 0;
  float m[20];
  env->GetFloatArrayRegion(array, 0, 20, m);
  for (const int i : {4, 9, 14, 19})
    m[i] *= 1.0F / 255.0F;
  return reinterpret_cast<jlong>(SkColorFilters::Matrix(m).release());
}
jlong Paint_nSetPathEffect(jlong p, jlong e) {
  // Apply the SkPathEffect (e.g. DashPathEffect) to the paint so dashed strokes
  // actually render; e==0 clears it. The effect is a ref-counted SkPathEffect*
  // (see DashPathEffect_nativeCreate).
  ACLP(p);
  if (ap != nullptr)
    ap->paint.setPathEffect(sk_ref_sp(reinterpret_cast<SkPathEffect*>(e)));
  return e;
}
// The filter is a ref-counted SkMaskFilter* (see
// BlurMaskFilter_nativeConstructor); 0 clears it.
jlong Paint_nSetMaskFilter(jlong p, jlong f) {
  ACLP(p);
  if (ap != nullptr)
    ap->paint.setMaskFilter(sk_ref_sp(reinterpret_cast<SkMaskFilter*>(f)));
  return f;
}
// BlurMaskFilter(radius, style): the style is NORMAL 0, SOLID 1, OUTER 2,
// INNER 3, the same numbers as SkBlurStyle. The sigma is the one Android
// derives from the radius.
jlong BlurMaskFilter_nativeConstructor(JNIEnv*,
                                       jclass,
                                       jfloat radius,
                                       jint style) {
  if (!(radius > 0.0f) || style < 0 || style > 3)
    return 0;
  const float sigma = 0.57735f * radius + 0.5f;
  return reinterpret_cast<jlong>(
      SkMaskFilter::MakeBlur(static_cast<SkBlurStyle>(style), sigma).release());
}
// EmbossMaskFilter: no emboss here; 0 is a paint with no mask filter.
jlong EmbossMaskFilter_nativeConstructor(JNIEnv*,
                                         jclass,
                                         jfloatArray,
                                         jfloat,
                                         jfloat,
                                         jfloat) {
  return 0;
}
void MaskFilter_nativeDestructor(JNIEnv*, jclass, jlong filter) {
  SkSafeUnref(reinterpret_cast<SkMaskFilter*>(filter));
}
void Paint_nSetShadowLayer(jlong, jfloat, jfloat, jfloat, jlong, jlong) {}
void Paint_nSetDither(jlong p, jboolean d) {
  ACLP(p);
  if (ap)
    ap->paint.setDither(d);
}
void Paint_nSetLinearText(jlong p, jboolean on) {
  ACLP(p);
  if (ap)
    ap->font.setLinearMetrics(on != JNI_FALSE);
}
void Paint_nSetSubpixelText(jlong p, jboolean on) {
  ACLP(p);
  if (ap)
    ap->font.setSubpixel(on);
}
void Paint_nSetUnderlineText(jlong p, jboolean on) {
  ACLP(p);
  if (ap)
    ap->underline = on != JNI_FALSE;
}
jint Paint_nGetHinting(jlong p) {
  ACLP(p);
  return ap ? static_cast<jint>(ap->font.getHinting()) : 0;
}
void Paint_nSetHinting(jlong p, jint h) {
  ACLP(p);
  if (ap)
    ap->font.setHinting(static_cast<SkFontHinting>(h));
}
jfloat Paint_nGetWordSpacing(jlong) {
  return 0;
}
void Paint_nSetWordSpacing(jlong, jfloat) {}
jint Paint_nGetStartHyphenEdit(jlong) {
  return 0;
}
jint Paint_nGetEndHyphenEdit(jlong) {
  return 0;
}
void Paint_nSetStartHyphenEdit(jlong, jint) {}
void Paint_nSetEndHyphenEdit(jlong, jint) {}
void Paint_nSetFontFeatureSettings(JNIEnv*, jclass, jlong, jstring) {}
void Paint_nSetFakeBoldText(jlong p, jboolean on) {
  ACLP(p);
  if (ap)
    ap->font.setEmbolden(on);
}
void Paint_nSetFilterBitmap(jlong p, jboolean on) {
  ACLP(p);
  if (ap)
    ap->filterBitmap = on != JNI_FALSE;
}
void Paint_nSetStrikeThruText(jlong p, jboolean on) {
  ACLP(p);
  if (ap)
    ap->strikeThru = on != JNI_FALSE;
}
void Paint_nSetUnderlineTextFlag(jlong, jboolean) {}
jboolean Paint_nIsElegantTextHeight(jlong) {
  return JNI_FALSE;
}
void Paint_nSetElegantTextHeight(jlong, jboolean) {}
jboolean Paint_nHasShadowLayer(jlong) {
  return JNI_FALSE;
}
jfloat Paint_nAscent(jlong p) {
  ACLP(p);
  if (!ap)
    return 0;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  return m.fAscent;
}
jfloat Paint_nDescent(jlong p) {
  ACLP(p);
  if (!ap)
    return 0;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  return m.fDescent;
}
jfloat Paint_nGetUnderlinePosition(jlong p) {
  ACLP(p);
  if (!ap)
    return 0;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  float u = 0;
  m.hasUnderlinePosition(&u);
  return u;
}
jfloat Paint_nGetUnderlineThickness(jlong p) {
  ACLP(p);
  if (!ap)
    return 0;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  float t = 0;
  m.hasUnderlineThickness(&t);
  return t;
}
jfloat Paint_nGetStrikeThruPosition(jlong p) {
  ACLP(p);
  if (!ap)
    return 0;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  return m.fAscent / 2.0f;
}
jfloat Paint_nGetStrikeThruThickness(jlong p) {
  ACLP(p);
  if (!ap)
    return 0;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  float t = 0;
  m.hasUnderlineThickness(&t);
  return t;
}
jboolean Paint_nEqualsForTextMeasurement(jlong a, jlong b) {
  auto* pa = reinterpret_cast<AclPaint*>(a);
  auto* pb = reinterpret_cast<AclPaint*>(b);
  return (pa && pb && pa->font.getSize() == pb->font.getSize() &&
          pa->font.getTypeface() == pb->font.getTypeface())
             ? JNI_TRUE
             : JNI_FALSE;
}
// Approximate: the fill path of a shape is the shape itself (no stroke
// expansion modeled).
jboolean Paint_nGetFillPath(jlong, jlong src, jlong dst) {
  auto* s = reinterpret_cast<SkPath*>(src);
  auto* d = reinterpret_cast<SkPath*>(dst);
  if (s == nullptr || d == nullptr)
    return JNI_FALSE;
  *d = *s;
  return JNI_TRUE;
}
// nGetFontMetrics(paint, Paint$FontMetrics) — fill
// top/ascent/descent/bottom/leading; return the recommended line spacing.
jfloat Paint_nGetFontMetrics(JNIEnv* env, jclass, jlong p, jobject fm) {
  auto* ap = reinterpret_cast<AclPaint*>(p);
  if (ap == nullptr)
    return 0;
  SkFontMetrics m;
  const float spacing = ap->font.getMetrics(&m);
  if (fm != nullptr) {
    static jfieldID ft = nullptr, fa, fd, fb, fl;
    if (ft == nullptr) {
      jclass c = env->GetObjectClass(fm);
      ft = env->GetFieldID(c, "top", "F");
      fa = env->GetFieldID(c, "ascent", "F");
      fd = env->GetFieldID(c, "descent", "F");
      fb = env->GetFieldID(c, "bottom", "F");
      fl = env->GetFieldID(c, "leading", "F");
    }
    env->SetFloatField(fm, ft, m.fTop);
    env->SetFloatField(fm, fa, m.fAscent);
    env->SetFloatField(fm, fd, m.fDescent);
    env->SetFloatField(fm, fb, m.fBottom);
    env->SetFloatField(fm, fl, m.fLeading);
  }
  return spacing;
}
// Paint.hasGlyph: whether the string is drawn as a glyph of some font. For
// one character, whether the paint's typeface or a fallback font has it. A
// longer string (a ligature, an emoji sequence) is said to be one, as before:
// telling needs shaping.
jboolean Paint_nHasGlyph(JNIEnv* env, jclass, jlong p, jint, jstring text) {
  const auto* ap = reinterpret_cast<const AclPaint*>(p);
  if (ap == nullptr || text == nullptr)
    return JNI_FALSE;
  const int n = env->GetStringLength(text);
  if (n == 0)
    return JNI_FALSE;
  const jchar* chars = env->GetStringChars(text, nullptr);
  if (chars == nullptr)
    return JNI_FALSE;
  int i = 0;
  const SkUnichar cp = next_utf16(chars, n, &i);
  const bool one = i == n;
  env->ReleaseStringChars(text, chars);
  if (!one)
    return JNI_TRUE;
  return ap->font.unicharToGlyph(cp) != 0 ||
                 FallbackFonts::get().find(cp) != nullptr
             ? JNI_TRUE
             : JNI_FALSE;
}
// Advance width of UTF-16 units [start, offset) — text run measurement for
// layout.
jfloat Paint_nGetRunAdvance(JNIEnv* env,
                            jclass,
                            jlong p,
                            jcharArray text,
                            jint start,
                            jint /*end*/,
                            jint /*ctxStart*/,
                            jint /*ctxEnd*/,
                            jboolean /*isRtl*/,
                            jint offset) {
  auto* ap = reinterpret_cast<AclPaint*>(p);
  if (ap == nullptr || text == nullptr)
    return 0;
  jchar* chars = env->GetCharArrayElements(text, nullptr);
  if (chars == nullptr)
    return 0;
  const jsize len = env->GetArrayLength(text);
  const int s = start < 0 ? 0 : start;
  const int o = offset > len ? len : offset;
  float adv = 0;
  if (o > s)
    adv = measure_utf16(ap, chars + s, o - s);
  env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  return adv;
}
// Offset whose advance from start is closest to `advance` (per-unit walk).
jint Paint_nGetOffsetForAdvance(JNIEnv* env,
                                jclass,
                                jlong p,
                                jcharArray text,
                                jint start,
                                jint end,
                                jint,
                                jint,
                                jboolean,
                                jfloat advance) {
  auto* ap = reinterpret_cast<AclPaint*>(p);
  if (ap == nullptr || text == nullptr)
    return start;
  jchar* chars = env->GetCharArrayElements(text, nullptr);
  if (chars == nullptr)
    return start;
  const jsize len = env->GetArrayLength(text);
  const int s = start < 0 ? 0 : start;
  const int e = end > len ? len : end;
  float acc = 0;
  int off = s;
  std::vector<jfloat> adv(static_cast<std::size_t>(e > s ? e - s : 0), 0.0f);
  if (e > s)
    unit_advances(ap, chars + s, e - s, adv.data());
  for (int i = s; i < e; ++i) {
    const float w = adv[static_cast<std::size_t>(i - s)];
    if (acc + w * 0.5f > advance)
      break;
    acc += w;
    off = i + 1;
  }
  env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  return off;
}
void fill_metrics_int(JNIEnv* env, AclPaint* ap, jobject fmi) {
  if (fmi == nullptr)
    return;
  SkFontMetrics m;
  ap->font.getMetrics(&m);
  static jfieldID ft = nullptr, fa, fd, fb, fl;
  if (ft == nullptr) {
    jclass c = env->GetObjectClass(fmi);
    ft = env->GetFieldID(c, "top", "I");
    fa = env->GetFieldID(c, "ascent", "I");
    fd = env->GetFieldID(c, "descent", "I");
    fb = env->GetFieldID(c, "bottom", "I");
    fl = env->GetFieldID(c, "leading", "I");
  }
  env->SetIntField(fmi, ft, static_cast<jint>(std::floor(m.fTop)));
  env->SetIntField(fmi, fa, static_cast<jint>(std::floor(m.fAscent)));
  env->SetIntField(fmi, fd, static_cast<jint>(std::ceil(m.fDescent)));
  env->SetIntField(fmi, fb, static_cast<jint>(std::ceil(m.fBottom)));
  env->SetIntField(fmi, fl, static_cast<jint>(std::ceil(m.fLeading)));
}
void Paint_nGetFontMetricsIntForTextChars(JNIEnv* env,
                                          jclass,
                                          jlong p,
                                          jcharArray,
                                          jint,
                                          jint,
                                          jint,
                                          jint,
                                          jboolean,
                                          jobject fmi) {
  if (auto* ap = reinterpret_cast<AclPaint*>(p))
    fill_metrics_int(env, ap, fmi);
}
void Paint_nGetFontMetricsIntForTextString(JNIEnv* env,
                                           jclass,
                                           jlong p,
                                           jstring,
                                           jint,
                                           jint,
                                           jint,
                                           jint,
                                           jboolean,
                                           jobject fmi) {
  if (auto* ap = reinterpret_cast<AclPaint*>(p))
    fill_metrics_int(env, ap, fmi);
}
void Paint_nGetCharArrayBounds(JNIEnv* env,
                               jclass,
                               jlong p,
                               jcharArray text,
                               jint index,
                               jint count,
                               jint,
                               jobject rect) {
  auto* ap = reinterpret_cast<AclPaint*>(p);
  if (ap == nullptr || text == nullptr || rect == nullptr)
    return;
  jchar* chars = env->GetCharArrayElements(text, nullptr);
  if (chars == nullptr)
    return;
  const jsize len = env->GetArrayLength(text);
  const int i = index < 0 ? 0 : index;
  const int cnt = (i + count > len) ? (len - i) : count;
  SkRect b{};
  if (cnt > 0)
    measure_utf16(ap, chars + i, cnt, &b);
  env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  static jfieldID fl = nullptr, ft, fr, fb;
  if (fl == nullptr) {
    jclass c = env->GetObjectClass(rect);
    fl = env->GetFieldID(c, "left", "I");
    ft = env->GetFieldID(c, "top", "I");
    fr = env->GetFieldID(c, "right", "I");
    fb = env->GetFieldID(c, "bottom", "I");
  }
  env->SetIntField(rect, fl, static_cast<jint>(std::floor(b.fLeft)));
  env->SetIntField(rect, ft, static_cast<jint>(std::floor(b.fTop)));
  env->SetIntField(rect, fr, static_cast<jint>(std::ceil(b.fRight)));
  env->SetIntField(rect, fb, static_cast<jint>(std::ceil(b.fBottom)));
}
// Cursor motion: step one unit toward the run direction (no grapheme
// clustering). (long, text, contextStart, contextEnd, dir, offset, cursorOpt)
jint Paint_nGetTextRunCursorChars(JNIEnv*,
                                  jclass,
                                  jlong,
                                  jcharArray,
                                  jint,
                                  jint,
                                  jint,
                                  jint offset,
                                  jint opt) {
  return opt == 0 /*AFTER*/ ? offset + 1
                            : (opt == 2 /*BEFORE*/ ? offset - 1 : offset);
}
jint Paint_nGetTextRunCursorString(JNIEnv*,
                                   jclass,
                                   jlong,
                                   jstring,
                                   jint,
                                   jint,
                                   jint,
                                   jint offset,
                                   jint opt) {
  return opt == 0 ? offset + 1 : (opt == 2 ? offset - 1 : offset);
}
jint Paint_nBreakTextChars(JNIEnv* env,
                           jclass,
                           jlong p,
                           jcharArray text,
                           jint index,
                           jint count,
                           jfloat /*maxWidth*/,
                           jint /*bidiFlags*/,
                           jfloatArray measured) {
  auto* ap = reinterpret_cast<AclPaint*>(p);
  const int n = count < 0 ? -count : count;
  if (ap != nullptr && text != nullptr && measured != nullptr &&
      env->GetArrayLength(measured) > 0) {
    jchar* chars = env->GetCharArrayElements(text, nullptr);
    if (chars != nullptr) {
      const jsize len = env->GetArrayLength(text);
      const int i = index < 0 ? 0 : index;
      const int cnt = (i + n > len) ? (len - i) : n;
      const float w = cnt > 0 ? measure_utf16(ap, chars + i, cnt) : 0;
      env->SetFloatArrayRegion(measured, 0, 1, &w);
      env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
    }
  }
  return n;  // best-effort: everything fits (no wrapping in the measure stub)
}
jint Paint_nBreakTextString(JNIEnv* env,
                            jclass,
                            jlong p,
                            jstring text,
                            jboolean,
                            jfloat,
                            jint,
                            jfloatArray measured) {
  auto* ap = reinterpret_cast<AclPaint*>(p);
  if (text == nullptr)
    return 0;
  const jsize n = env->GetStringLength(text);
  if (ap != nullptr && measured != nullptr &&
      env->GetArrayLength(measured) > 0) {
    const jchar* chars = env->GetStringChars(text, nullptr);
    if (chars != nullptr) {
      const float w = n > 0 ? measure_utf16(ap, chars, n) : 0;
      env->SetFloatArrayRegion(measured, 0, 1, &w);
      env->ReleaseStringChars(text, chars);
    }
  }
  return n;
}
#undef ACLP
jlong Paint_nGetNativeFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_paint);
}
// @CriticalNative
void Paint_nSetColor(jlong paintPtr, jint color) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->paint.setColor(static_cast<SkColor>(color));
}
// An IEEE 754 half as a float: what android.util.Half.toFloat returns.
float half_to_float(std::uint16_t h) {
  const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16;
  std::uint32_t exponent = (h >> 10) & 0x1fu;
  std::uint32_t mantissa = h & 0x3ffu;
  std::uint32_t bits = 0;
  if (exponent == 0) {
    if (mantissa != 0) {  // subnormal: shift the leading one into place
      exponent = 1;
      while ((mantissa & 0x400u) == 0) {
        mantissa <<= 1;
        --exponent;
      }
      mantissa &= 0x3ffu;
      bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
    } else {
      bits = sign;
    }
  } else if (exponent == 0x1f) {
    bits = sign | 0x7f800000u | (mantissa << 13);  // infinity or NaN
  } else {
    bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
  }
  float f = 0;
  std::memcpy(&f, &bits, sizeof(f));
  return f;
}
// Paint.setColor(@ColorLong long): Color.pack's two layouts. With the low six
// bits (the color space id) zero the high 32 bits are an sRGB ARGB int;
// otherwise red, green and blue are halfs in bits 48, 32 and 16, alpha is ten
// bits from bit 6, and the color is in the space the handle names.
// @CriticalNative
void Paint_nSetColorLong(jlong paintPtr, jlong colorSpacePtr, jlong color) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr)
    return;
  const auto c = static_cast<std::uint64_t>(color);
  if ((c & 0x3fu) == 0) {
    ap->paint.setColor(
        static_cast<SkColor>(static_cast<std::uint32_t>(c >> 32)));
    return;
  }
  const SkColor4f wide{half_to_float(static_cast<std::uint16_t>(c >> 48)),
                       half_to_float(static_cast<std::uint16_t>(c >> 32)),
                       half_to_float(static_cast<std::uint16_t>(c >> 16)),
                       static_cast<float>((c >> 6) & 0x3ffu) / 1023.0F};
  ap->paint.setColor4f(wide, reinterpret_cast<SkColorSpace*>(colorSpacePtr));
}
// @CriticalNative — reset draw state; keep the resolved default typeface, reset
// size.
void Paint_nReset(jlong paintPtr) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr)
    return;
  ap->paint = SkPaint();
  ap->font = SkFont();
  ap->font.setTypeface(default_typeface());
  ap->font.setSize(16.0f);
  ap->filterBitmap = ap->underline = ap->strikeThru = ap->devKern = false;
}
// Paint's Java flags, as hwui maps them (PaintImpl.cpp, Apache-2.0): some to
// the SkPaint, some to the SkFont, the rest kept beside them. Bits hwui does
// not keep (LCD, vertical text) are dropped, as there. The font's edging is
// left as a4l sets it; hwui also aliases text whose paint is not antialiased.
constexpr jint kAntiAliasFlag = 0x01, kFilterBitmapFlag = 0x02,
               kDitherFlag = 0x04, kUnderlineFlag = 0x08,
               kStrikeThruFlag = 0x10, kFakeBoldFlag = 0x20,
               kLinearTextFlag = 0x40, kSubpixelTextFlag = 0x80,
               kDevKernFlag = 0x100, kEmbeddedBitmapFlag = 0x400,
               kForceAutoHintingFlag = 0x800;
// @CriticalNative
void Paint_nSetFlags(jlong paintPtr, jint flags) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr)
    return;
  ap->paint.setAntiAlias((flags & kAntiAliasFlag) != 0);
  ap->paint.setDither((flags & kDitherFlag) != 0);
  ap->font.setEmbolden((flags & kFakeBoldFlag) != 0);
  ap->font.setLinearMetrics((flags & kLinearTextFlag) != 0);
  ap->font.setSubpixel((flags & kSubpixelTextFlag) != 0);
  ap->font.setEmbeddedBitmaps((flags & kEmbeddedBitmapFlag) != 0);
  ap->font.setForceAutoHinting((flags & kForceAutoHintingFlag) != 0);
  ap->filterBitmap = (flags & kFilterBitmapFlag) != 0;
  ap->underline = (flags & kUnderlineFlag) != 0;
  ap->strikeThru = (flags & kStrikeThruFlag) != 0;
  ap->devKern = (flags & kDevKernFlag) != 0;
}
// @CriticalNative — the flags back, from where nSetFlags and the one-flag
// setters (nSetAntiAlias, nSetFilterBitmap, ...) put them. Paint.isAntiAlias,
// isFilterBitmap and the others read them from here.
jint Paint_nGetFlags(jlong paintPtr) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr)
    return 0;
  const auto bit = [](bool on, jint flag) { return on ? flag : 0; };
  return bit(ap->paint.isAntiAlias(), kAntiAliasFlag) |
         bit(ap->paint.isDither(), kDitherFlag) |
         bit(ap->font.isEmbolden(), kFakeBoldFlag) |
         bit(ap->font.isLinearMetrics(), kLinearTextFlag) |
         bit(ap->font.isSubpixel(), kSubpixelTextFlag) |
         bit(ap->font.isEmbeddedBitmaps(), kEmbeddedBitmapFlag) |
         bit(ap->font.isForceAutoHinting(), kForceAutoHintingFlag) |
         bit(ap->filterBitmap, kFilterBitmapFlag) |
         bit(ap->underline, kUnderlineFlag) |
         bit(ap->strikeThru, kStrikeThruFlag) | bit(ap->devKern, kDevKernFlag);
}
// @FastNative — minikin locale id; no-op (no text in the raster subset).
jint Paint_nSetTextLocales(JNIEnv*, jclass, jlong, jstring) {
  return 0;
}
// @CriticalNative — set-by-cached-id fast path; no-op.
void Paint_nSetTextLocalesByMinikinLocaleListId(jlong, jint) {}
// @CriticalNative — Paint.Style: FILL=0, STROKE=1, FILL_AND_STROKE=2
// (SkPaint::Style matches).
void Paint_nSetStyle(jlong paintPtr, jint style) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->paint.setStyle(static_cast<SkPaint::Style>(style));
}
// @CriticalNative
void Paint_nSetStrokeWidth(jlong paintPtr, jfloat width) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->paint.setStrokeWidth(width);
}
// @CriticalNative — Paint.nSetXfermode(paint, porterDuffMode): the int is an
// SkBlendMode value (PorterDuff.Mode.nativeInt aligns with SkBlendMode). Modern
// Paint keeps the blend mode on the paint (no SkXfermode object). Used by
// Material MaterialShapeDrawable.
void Paint_nSetXfermode(jlong paintPtr, jint mode) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr)
    return;
  if (mode >= 0 && mode <= static_cast<jint>(SkBlendMode::kLastMode))
    ap->paint.setBlendMode(static_cast<SkBlendMode>(mode));
}
// @CriticalNative — Paint.Cap: BUTT=0, ROUND=1, SQUARE=2 (SkPaint::Cap
// matches).
void Paint_nSetStrokeCap(jlong paintPtr, jint cap) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->paint.setStrokeCap(static_cast<SkPaint::Cap>(cap));
}
// @CriticalNative
void Paint_nSetAntiAlias(jlong paintPtr, jboolean aa) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->paint.setAntiAlias(aa != JNI_FALSE);
}
// @CriticalNative — set the paint's shader (handle-only); returns the shader
// handle.
jlong Paint_nSetShader(jlong paintPtr, jlong shader) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->paint.setShader(sk_ref_sp(reinterpret_cast<SkShader*>(shader)));
  return shader;
}
// @CriticalNative — text size in pixels (into the SkFont; SkPaint no longer
// holds it).
void Paint_nSetTextSize(jlong paintPtr, jfloat textSize) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap != nullptr)
    ap->font.setSize(textSize);
}
// @FastNative — fill Paint.FontMetricsInt (top/ascent/descent/bottom/leading)
// from the SkFont.
jint Paint_nGetFontMetricsInt(JNIEnv* env,
                              jclass,
                              jlong paintPtr,
                              jobject fmi) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr)
    return 0;
  SkFontMetrics m{};
  ap->font.getMetrics(&m);
  const int ascent = static_cast<int>(std::floor(m.fAscent));
  const int descent = static_cast<int>(std::ceil(m.fDescent));
  if (fmi != nullptr) {
    jclass c = env->GetObjectClass(fmi);
    const auto set = [&](const char* f, int v) {
      if (jfieldID id = env->GetFieldID(c, f, "I"))
        env->SetIntField(fmi, id, v);
    };
    set("top", static_cast<int>(std::floor(m.fTop)));
    set("ascent", ascent);
    set("descent", descent);
    set("bottom", static_cast<int>(std::ceil(m.fBottom)));
    set("leading", static_cast<int>(std::ceil(m.fLeading)));
    env->DeleteLocalRef(c);
  }
  return descent - ascent;
}
// Backs Paint.measureText / getTextWidths: return the total advance of
// text[start,end); fill the advance of each UTF-16 unit if the array is
// provided. start and end count UTF-16 units, as the String's indexes do. (They
// were applied to the string's modified UTF-8, so text with a character past
// ASCII before `end` was measured short.) No shaping.
jfloat Paint_nGetTextAdvances(JNIEnv* env,
                              jclass,
                              jlong paintPtr,
                              jstring text,
                              jint start,
                              jint end,
                              jint,
                              jint,
                              jint,
                              jfloatArray advances,
                              jint advIdx) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr || text == nullptr)
    return 0.0f;
  const jchar* chars = env->GetStringChars(text, nullptr);
  if (chars == nullptr)
    return 0.0f;
  const int len = env->GetStringLength(text);
  const int s = start < 0 ? 0 : start;
  const int e = end > len ? len : end;
  float total = 0.0f;
  if (e > s) {
    if (advances != nullptr) {
      std::vector<jfloat> adv(static_cast<std::size_t>(e - s), 0.0f);
      total = unit_advances(ap, chars + s, e - s, adv.data());
      env->SetFloatArrayRegion(advances, advIdx, e - s, adv.data());
    } else {
      total = measure_utf16(ap, chars + s, e - s);
    }
  }
  env->ReleaseStringChars(text, chars);
  return total;
}
// Paint.getTextRunAdvances / measureText(char[]): the char[] overload of
// nGetTextAdvances. Fills `advances` with the per-UTF-16-code-unit advance and
// returns the total. Same per-unit measure as the String version (adequate for
// layout width without full cluster shaping). Text is UTF-16.
jfloat Paint_nGetTextAdvancesChars(JNIEnv* env,
                                   jclass,
                                   jlong paintPtr,
                                   jcharArray chars,
                                   jint index,
                                   jint count,
                                   jint /*ctxIndex*/,
                                   jint /*ctxCount*/,
                                   jint /*flags*/,
                                   jfloatArray advances,
                                   jint advIdx) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr || chars == nullptr || count <= 0)
    return 0.0f;
  jchar* buf = env->GetCharArrayElements(chars, nullptr);
  if (buf == nullptr)
    return 0.0f;
  const int arlen = env->GetArrayLength(chars);
  const int s = index < 0 ? 0 : index;
  const int e = (index + count) > arlen ? arlen : (index + count);
  float total = 0.0f;
  if (e > s) {
    if (advances != nullptr) {
      std::vector<jfloat> adv(static_cast<std::size_t>(e - s), 0.0f);
      total = unit_advances(ap, buf + s, e - s, adv.data());
      env->SetFloatArrayRegion(advances, advIdx, e - s, adv.data());
    } else {
      total = measure_utf16(ap, buf + s, e - s);
    }
  }
  env->ReleaseCharArrayElements(chars, buf, JNI_ABORT);
  return total;
}
// Backs Paint.getTextBounds(String): fill the Rect with the text's tight bounds
// (relative to the baseline at the origin — top is negative, matching Skia's
// measureText bounds).
void Paint_nGetStringBounds(JNIEnv* env,
                            jclass,
                            jlong paintPtr,
                            jstring text,
                            jint start,
                            jint end,
                            jint,
                            jobject rect) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  if (ap == nullptr || text == nullptr || rect == nullptr)
    return;
  const jchar* chars = env->GetStringChars(text, nullptr);
  if (chars == nullptr)
    return;
  const int len = env->GetStringLength(text);
  const int s = start < 0 ? 0 : start;
  const int e = end > len ? len : end;
  SkRect b = SkRect::MakeEmpty();
  if (e > s)
    measure_utf16(ap, chars + s, e - s, &b);
  env->ReleaseStringChars(text, chars);
  jclass rc = env->GetObjectClass(rect);
  const auto set = [&](const char* f, int v) {
    if (jfieldID id = env->GetFieldID(rc, f, "I"))
      env->SetIntField(rect, id, v);
  };
  set("left", static_cast<int>(std::floor(b.fLeft)));
  set("top", static_cast<int>(std::floor(b.fTop)));
  set("right", static_cast<int>(std::ceil(b.fRight)));
  set("bottom", static_cast<int>(std::ceil(b.fBottom)));
  env->DeleteLocalRef(rc);
}

// Backs both forms of Paint.getTextPath, which check the range: the text's
// outline replaces what is in the path. The paint's alignment moves it.
void text_path(const AclPaint* ap,
               const jchar* text,
               int n,
               jfloat x,
               jfloat y,
               SkPath* path) {
  if (n <= 0) {
    path->reset();
    return;
  }
  *path = path_of_utf16(ap, text, n, x + align_offset(ap, text, n), y);
}
void Paint_nGetTextPath(JNIEnv* env,
                        jclass,
                        jlong paintPtr,
                        jint,
                        jstring text,
                        jint start,
                        jint end,
                        jfloat x,
                        jfloat y,
                        jlong path) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  auto* out = reinterpret_cast<SkPath*>(path);
  if (ap == nullptr || out == nullptr || text == nullptr)
    return;
  const jchar* chars = env->GetStringChars(text, nullptr);
  if (chars == nullptr)
    return;
  text_path(ap, chars + start, end - start, x, y, out);
  env->ReleaseStringChars(text, chars);
}
void Paint_nGetTextPathChars(JNIEnv* env,
                             jclass,
                             jlong paintPtr,
                             jint,
                             jcharArray text,
                             jint index,
                             jint count,
                             jfloat x,
                             jfloat y,
                             jlong path) {
  auto* ap = reinterpret_cast<AclPaint*>(paintPtr);
  auto* out = reinterpret_cast<SkPath*>(path);
  if (ap == nullptr || out == nullptr || text == nullptr)
    return;
  jchar* chars = env->GetCharArrayElements(text, nullptr);
  if (chars == nullptr)
    return;
  text_path(ap, chars + index, count, x, y, out);
  env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
}

// ── ColorSpace$Rgb (createBitmap's sRGB)
// ────────────────────────────────────────
jlong ColorSpaceRgb_nativeCreate(JNIEnv*,
                                 jclass,
                                 jfloat,
                                 jfloat,
                                 jfloat,
                                 jfloat,
                                 jfloat,
                                 jfloat,
                                 jfloat,
                                 jfloatArray) {
  // Minimal: sRGB (the transfer/gamut params are ignored for the first
  // milestone).
  return reinterpret_cast<jlong>(SkColorSpace::MakeSRGB().release());
}
jlong ColorSpaceRgb_nativeGetNativeFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_colorspace);
}

// ── PathParser (android.util.PathParser$PathData)
// ─────────────────────────────── A PathData is just an SkPath parsed from an
// SVG-style path string. VectorDrawable holds one per <path> (for
// morphing/animation); the render path is set separately via
// VectorDrawable.nSetPathString.
struct AclPathData {
  SkPath path;
};

// Two paths can morph iff their verb sequences are identical — same verbs in
// the same order. AOSP compares the parsed PathData verbs + point counts; for
// an SkPath the point count is fixed by the verb, so matching verbs is the same
// test. AnimatorInflater.canMorph() gates inflation of every animated button
// drawable (btn_check_material_anim etc.), so a wrong `false` here means no
// CheckBox / Switch / RadioButton can inflate at all.
//
// RawIter gives the verbs as they were parsed. Iter adds a line before a close
// where the last point is not the first one to the bit, which rounding decides:
// the text selection toolbar's arrow could not be inflated for it.
bool skpath_can_morph(const SkPath& a, const SkPath& b) {
  SkPath::RawIter ia(a), ib(b);
  SkPoint pa[4], pb[4];
  for (;;) {
    const SkPath::Verb va = ia.next(pa);
    const SkPath::Verb vb = ib.next(pb);
    if (va != vb)
      return false;
    if (va == SkPath::kDone_Verb)
      return true;
  }
}

// out = lerp(from, to, t), point by point. from/to must have matching verb
// structure (the caller checked canMorph); if they somehow don't, bail so the
// animation freezes rather than draws garbage.
bool skpath_interpolate(SkPath* out,
                        const SkPath& from,
                        const SkPath& to,
                        float t) {
  const auto lerp = [t](SkPoint a, SkPoint b) {
    return SkPoint::Make(a.fX + (b.fX - a.fX) * t, a.fY + (b.fY - a.fY) * t);
  };
  SkPath::RawIter fi(from), ti(to);
  SkPoint fp[4], tp[4];
  SkPath r;
  for (;;) {
    const SkPath::Verb fv = fi.next(fp);
    const SkPath::Verb tv = ti.next(tp);
    if (fv != tv)
      return false;
    switch (fv) {
      case SkPath::kMove_Verb:
        r.moveTo(lerp(fp[0], tp[0]));
        break;
      case SkPath::kLine_Verb:
        r.lineTo(lerp(fp[1], tp[1]));
        break;
      case SkPath::kQuad_Verb:
        r.quadTo(lerp(fp[1], tp[1]), lerp(fp[2], tp[2]));
        break;
      case SkPath::kConic_Verb:
        r.conicTo(lerp(fp[1], tp[1]), lerp(fp[2], tp[2]),
                  fi.conicWeight() + (ti.conicWeight() - fi.conicWeight()) * t);
        break;
      case SkPath::kCubic_Verb:
        r.cubicTo(lerp(fp[1], tp[1]), lerp(fp[2], tp[2]), lerp(fp[3], tp[3]));
        break;
      case SkPath::kClose_Verb:
        r.close();
        break;
      case SkPath::kDone_Verb:
        *out = r;
        return true;
    }
  }
}
jlong PathData_nCreateEmpty(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new AclPathData());
}
jlong PathData_nCreateFromString(JNIEnv* env,
                                 jclass,
                                 jstring str,
                                 jint /*len*/) {
  auto* pd = new AclPathData();
  if (str != nullptr) {
    const char* s = env->GetStringUTFChars(str, nullptr);
    if (s != nullptr) {
      SkParsePath::FromSVGString(s, &pd->path);
      env->ReleaseStringUTFChars(str, s);
    }
  }
  return reinterpret_cast<jlong>(pd);
}
jlong PathData_nCreateCopy(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<AclPathData*>(src);
  return reinterpret_cast<jlong>(s != nullptr ? new AclPathData(*s)
                                              : new AclPathData());
}
void PathData_nSet(JNIEnv*, jclass, jlong dst, jlong src) {
  auto* d = reinterpret_cast<AclPathData*>(dst);
  auto* s = reinterpret_cast<AclPathData*>(src);
  if (d != nullptr && s != nullptr)
    d->path = s->path;
}
void PathData_nParseString(JNIEnv* env,
                           jclass,
                           jlong pd,
                           jstring str,
                           jint /*len*/) {
  auto* d = reinterpret_cast<AclPathData*>(pd);
  if (d == nullptr || str == nullptr)
    return;
  const char* s = env->GetStringUTFChars(str, nullptr);
  if (s != nullptr) {
    d->path.reset();
    SkParsePath::FromSVGString(s, &d->path);
    env->ReleaseStringUTFChars(str, s);
  }
}
void PathData_nCreatePathFromData(JNIEnv*, jclass, jlong outPath, jlong pd) {
  auto* p = reinterpret_cast<SkPath*>(outPath);
  auto* d = reinterpret_cast<AclPathData*>(pd);
  if (p != nullptr && d != nullptr)
    *p = d->path;
}
// nInterpolatePathData(out, from, to, fraction): out = from*(1-fraction) +
// to*fraction.
jboolean PathData_nInterpolate(JNIEnv*,
                               jclass,
                               jlong out,
                               jlong from,
                               jlong to,
                               jfloat fraction) {
  auto* o = reinterpret_cast<AclPathData*>(out);
  auto* f = reinterpret_cast<AclPathData*>(from);
  auto* t = reinterpret_cast<AclPathData*>(to);
  if (o == nullptr || f == nullptr || t == nullptr)
    return JNI_FALSE;
  return skpath_interpolate(&o->path, f->path, t->path, fraction) ? JNI_TRUE
                                                                  : JNI_FALSE;
}
jboolean PathData_nCanMorph(JNIEnv*, jclass, jlong from, jlong to) {
  auto* f = reinterpret_cast<AclPathData*>(from);
  auto* t = reinterpret_cast<AclPathData*>(to);
  if (f == nullptr || t == nullptr)
    return JNI_FALSE;
  return skpath_can_morph(f->path, t->path) ? JNI_TRUE : JNI_FALSE;
}
void PathData_nFinalize(JNIEnv*, jclass, jlong pd) {
  delete reinterpret_cast<AclPathData*>(pd);
}
// nParseStringForPath(long skPath, String, int): parse an SVG string into an
// SkPath.
void PathParser_nParseStringForPath(JNIEnv* env,
                                    jclass,
                                    jlong skPath,
                                    jstring str,
                                    jint /*len*/) {
  auto* p = reinterpret_cast<SkPath*>(skPath);
  if (p == nullptr || str == nullptr)
    return;
  const char* s = env->GetStringUTFChars(str, nullptr);
  if (s != nullptr) {
    p->reset();
    SkParsePath::FromSVGString(s, p);
    env->ReleaseStringUTFChars(str, s);
  }
}

// ── VectorDrawable (android.graphics.drawable.VectorDrawable)
// ──────────────────── A retained SkPath/SkPaint scene-graph (Tree → Groups →
// FullPaths/ClipPaths). a4l dropped hwui (ADR-4), so nDraw renders the tree
// DIRECTLY onto the (GPU Ganesh) SkCanvas instead of hwui's
// bitmap-cache/texture-atlas indirection.

// ABI-compatible with android::VirtualLightRefBase (hwui, off our include
// path): a vtable ptr + an atomic refcount, deleting on last release.
// com.android.internal. util.VirtualRefBasePtr (in libhwui) reinterpret_casts
// the tree ptr to this and inc/decStrongs it, so the layout must match. Only
// the Tree is Java-ref-managed.
class VirtualLightRefBase {
 public:
  virtual ~VirtualLightRefBase() = default;
  void incStrong(const void*) const {
    mRefCount.fetch_add(1, std::memory_order_relaxed);
  }
  void decStrong(const void*) const {
    if (mRefCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
      delete this;
  }

 private:
  mutable std::atomic<int32_t> mRefCount{0};
};

SkColor vd_apply_alpha(SkColor color, float alpha) {
  return SkColorSetA(color, static_cast<U8CPU>(SkColorGetA(color) * alpha));
}
void vd_apply_trim(SkPath* out,
                   const SkPath& in,
                   float start,
                   float end,
                   float offset) {
  if (start == 0.0f && end == 1.0f) {
    *out = in;
    return;
  }
  out->reset();
  if (start == end)
    return;
  SkPathMeasure measure(in, false);
  const float len = measure.getLength();
  const float s = len * std::fmod(start + offset, 1.0f);
  const float e = len * std::fmod(end + offset, 1.0f);
  if (s > e) {
    measure.getSegment(s, len, out, true);
    if (e > 0)
      measure.getSegment(0, e, out, true);
  } else {
    measure.getSegment(s, e, out, true);
  }
}

struct VDNode {
  std::string name;
  virtual ~VDNode() = default;
  virtual void draw(SkCanvas*, bool antiAlias) = 0;
  virtual std::unique_ptr<VDNode> clone() const = 0;
};

struct VDFullPath : VDNode {
  SkPath path;
  float strokeWidth = 0;
  SkColor strokeColor = SK_ColorTRANSPARENT;
  float strokeAlpha = 1;
  SkColor fillColor = SK_ColorTRANSPARENT;
  float fillAlpha = 1;
  float trimStart = 0, trimEnd = 1, trimOffset = 0;
  int strokeLineCap = 0, strokeLineJoin = 0;  // SkPaint::Cap/Join match
  float strokeMiter = 4;
  int fillType = 0;  // SkPathFillType: 0 winding, 1 even-odd
  sk_sp<SkShader> fillGradient, strokeGradient;

  SkPath renderPath() const {
    SkPath out;
    vd_apply_trim(&out, path, trimStart, trimEnd, trimOffset);
    if (fillGradient || fillColor != SK_ColorTRANSPARENT)
      out.setFillType(static_cast<SkPathFillType>(fillType));
    return out;
  }
  void draw(SkCanvas* c, bool antiAlias) override {
    const SkPath rp = renderPath();
    SkPaint fill;
    bool needsFill = false;
    if (fillGradient) {
      fill.setColor(vd_apply_alpha(SK_ColorBLACK, fillAlpha));
      fill.setShader(fillGradient);
      needsFill = true;
    } else if (fillColor != SK_ColorTRANSPARENT) {
      fill.setColor(vd_apply_alpha(fillColor, fillAlpha));
      needsFill = true;
    }
    if (needsFill) {
      fill.setStyle(SkPaint::kFill_Style);
      fill.setAntiAlias(antiAlias);
      c->drawPath(rp, fill);
    }
    SkPaint stroke;
    bool needsStroke = false;
    if (strokeGradient) {
      stroke.setColor(vd_apply_alpha(SK_ColorBLACK, strokeAlpha));
      stroke.setShader(strokeGradient);
      needsStroke = true;
    } else if (strokeColor != SK_ColorTRANSPARENT) {
      stroke.setColor(vd_apply_alpha(strokeColor, strokeAlpha));
      needsStroke = true;
    }
    if (needsStroke) {
      stroke.setStyle(SkPaint::kStroke_Style);
      stroke.setAntiAlias(antiAlias);
      stroke.setStrokeJoin(static_cast<SkPaint::Join>(strokeLineJoin));
      stroke.setStrokeCap(static_cast<SkPaint::Cap>(strokeLineCap));
      stroke.setStrokeMiter(strokeMiter);
      stroke.setStrokeWidth(strokeWidth);
      c->drawPath(rp, stroke);
    }
  }
  std::unique_ptr<VDNode> clone() const override {
    return std::make_unique<VDFullPath>(*this);
  }
};

struct VDClipPath : VDNode {
  SkPath path;
  void draw(SkCanvas* c, bool /*aa*/) override { c->clipPath(path, true); }
  std::unique_ptr<VDNode> clone() const override {
    return std::make_unique<VDClipPath>(*this);
  }
};

struct VDGroup : VDNode {
  float rotate = 0, pivotX = 0, pivotY = 0, scaleX = 1, scaleY = 1,
        translateX = 0, translateY = 0;
  std::vector<std::unique_ptr<VDNode>> children;
  void draw(SkCanvas* c, bool antiAlias) override {
    SkAutoCanvasRestore acr(c, true);
    SkMatrix m;
    m.reset();
    m.postTranslate(-pivotX, -pivotY);
    m.postScale(scaleX, scaleY);
    m.postRotate(rotate, 0, 0);
    m.postTranslate(translateX + pivotX, translateY + pivotY);
    c->concat(m);
    for (auto& ch : children)
      ch->draw(c, antiAlias);
  }
  std::unique_ptr<VDNode> clone() const override {
    auto g = std::make_unique<VDGroup>();
    g->name = name;
    g->rotate = rotate;
    g->pivotX = pivotX;
    g->pivotY = pivotY;
    g->scaleX = scaleX;
    g->scaleY = scaleY;
    g->translateX = translateX;
    g->translateY = translateY;
    for (const auto& ch : children)
      g->children.push_back(ch->clone());
    return g;
  }
};

struct VDTree : VirtualLightRefBase {
  std::unique_ptr<VDGroup> root;
  float viewportW = 0, viewportH = 0;
  float rootAlpha = 1;
  bool antiAlias = true;
  bool allowCaching = true;
};

// nCreate*
jlong VD_nCreateFullPath(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new VDFullPath());
}
jlong VD_nCreateFullPathCopy(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<VDFullPath*>(src);
  return reinterpret_cast<jlong>(s != nullptr ? new VDFullPath(*s)
                                              : new VDFullPath());
}
jlong VD_nCreateClipPath(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new VDClipPath());
}
jlong VD_nCreateClipPathCopy(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<VDClipPath*>(src);
  return reinterpret_cast<jlong>(s != nullptr ? new VDClipPath(*s)
                                              : new VDClipPath());
}
jlong VD_nCreateGroup(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new VDGroup());
}
jlong VD_nCreateGroupCopy(JNIEnv*, jclass, jlong src) {
  auto* s = reinterpret_cast<VDGroup*>(src);
  if (s == nullptr)
    return reinterpret_cast<jlong>(new VDGroup());
  return reinterpret_cast<jlong>(static_cast<VDGroup*>(s->clone().release()));
}
jlong VD_nCreateTree(JNIEnv*, jclass, jlong rootGroup) {
  auto* t = new VDTree();
  t->root.reset(
      reinterpret_cast<VDGroup*>(rootGroup));  // tree owns the root graph
  return reinterpret_cast<jlong>(t);
}
jlong VD_nCreateTreeFromCopy(JNIEnv*, jclass, jlong copyTree, jlong rootGroup) {
  auto* t = new VDTree();
  t->root.reset(reinterpret_cast<VDGroup*>(rootGroup));
  if (auto* c = reinterpret_cast<VDTree*>(copyTree)) {
    t->viewportW = c->viewportW;
    t->viewportH = c->viewportH;
    t->rootAlpha = c->rootAlpha;
    t->antiAlias = c->antiAlias;
    t->allowCaching = c->allowCaching;
  }
  return reinterpret_cast<jlong>(t);
}
void VD_nAddChild(JNIEnv*, jclass, jlong group, jlong child) {
  auto* g = reinterpret_cast<VDGroup*>(group);
  auto* ch = reinterpret_cast<VDNode*>(child);
  if (g != nullptr && ch != nullptr)
    g->children.emplace_back(ch);  // group owns the child
}

// Tree-level setters
void VD_nSetAllowCaching(JNIEnv*, jclass, jlong tree, jboolean allow) {
  if (auto* t = reinterpret_cast<VDTree*>(tree))
    t->allowCaching = allow;
}
void VD_nSetAntiAlias(JNIEnv*, jclass, jlong tree, jboolean aa) {
  if (auto* t = reinterpret_cast<VDTree*>(tree))
    t->antiAlias = aa;
}
jboolean VD_nSetRootAlpha(JNIEnv*, jclass, jlong tree, jfloat alpha) {
  auto* t = reinterpret_cast<VDTree*>(tree);
  if (t == nullptr)
    return JNI_FALSE;
  t->rootAlpha = alpha;
  return JNI_TRUE;
}
jfloat VD_nGetRootAlpha(JNIEnv*, jclass, jlong tree) {
  auto* t = reinterpret_cast<VDTree*>(tree);
  return t != nullptr ? t->rootAlpha : 1.0f;
}
void VD_nSetRendererViewportSize(JNIEnv*,
                                 jclass,
                                 jlong tree,
                                 jfloat w,
                                 jfloat h) {
  if (auto* t = reinterpret_cast<VDTree*>(tree)) {
    t->viewportW = w;
    t->viewportH = h;
  }
}
void VD_nSetName(JNIEnv* env, jclass, jlong nodePtr, jstring name) {
  auto* n = reinterpret_cast<VDNode*>(nodePtr);
  if (n == nullptr || name == nullptr)
    return;
  const char* s = env->GetStringUTFChars(name, nullptr);
  if (s != nullptr) {
    n->name = s;
    env->ReleaseStringUTFChars(name, s);
  }
}

// Path data
void VD_nSetPathString(JNIEnv* env,
                       jclass,
                       jlong pathPtr,
                       jstring str,
                       jint /*len*/) {
  auto* fp = reinterpret_cast<VDFullPath*>(pathPtr);
  if (fp == nullptr || str == nullptr)
    return;
  const char* s = env->GetStringUTFChars(str, nullptr);
  if (s != nullptr) {
    fp->path.reset();
    SkParsePath::FromSVGString(s, &fp->path);
    env->ReleaseStringUTFChars(str, s);
  }
}
void VD_nSetPathData(JNIEnv*, jclass, jlong pathPtr, jlong pathDataPtr) {
  auto* fp = reinterpret_cast<VDFullPath*>(pathPtr);
  auto* pd = reinterpret_cast<AclPathData*>(pathDataPtr);
  if (fp != nullptr && pd != nullptr)
    fp->path = pd->path;
}

// FullPath property setters (used by animation; inflation uses the bulk
// nUpdate).
#define VDFP(ptr)                                \
  auto* fp = reinterpret_cast<VDFullPath*>(ptr); \
  if (fp == nullptr)                             \
  return
void VD_nSetStrokeWidth(JNIEnv*, jclass, jlong p, jfloat v) {
  VDFP(p);
  fp->strokeWidth = v;
}
void VD_nSetStrokeColor(JNIEnv*, jclass, jlong p, jint v) {
  VDFP(p);
  fp->strokeColor = v;
}
void VD_nSetStrokeAlpha(JNIEnv*, jclass, jlong p, jfloat v) {
  VDFP(p);
  fp->strokeAlpha = v;
}
void VD_nSetFillColor(JNIEnv*, jclass, jlong p, jint v) {
  VDFP(p);
  fp->fillColor = v;
}
void VD_nSetFillAlpha(JNIEnv*, jclass, jlong p, jfloat v) {
  VDFP(p);
  fp->fillAlpha = v;
}
void VD_nSetTrimPathStart(JNIEnv*, jclass, jlong p, jfloat v) {
  VDFP(p);
  fp->trimStart = v;
}
void VD_nSetTrimPathEnd(JNIEnv*, jclass, jlong p, jfloat v) {
  VDFP(p);
  fp->trimEnd = v;
}
void VD_nSetTrimPathOffset(JNIEnv*, jclass, jlong p, jfloat v) {
  VDFP(p);
  fp->trimOffset = v;
}
void VD_nUpdateFullPathFillGradient(JNIEnv*, jclass, jlong p, jlong shader) {
  VDFP(p);
  fp->fillGradient = sk_ref_sp(reinterpret_cast<SkShader*>(shader));
}
void VD_nUpdateFullPathStrokeGradient(JNIEnv*, jclass, jlong p, jlong shader) {
  VDFP(p);
  fp->strokeGradient = sk_ref_sp(reinterpret_cast<SkShader*>(shader));
}
void VD_nUpdateFullPathProperties(JNIEnv*,
                                  jclass,
                                  jlong p,
                                  jfloat strokeWidth,
                                  jint strokeColor,
                                  jfloat strokeAlpha,
                                  jint fillColor,
                                  jfloat fillAlpha,
                                  jfloat trimStart,
                                  jfloat trimEnd,
                                  jfloat trimOffset,
                                  jfloat strokeMiter,
                                  jint strokeCap,
                                  jint strokeJoin,
                                  jint fillType) {
  VDFP(p);
  fp->strokeWidth = strokeWidth;
  fp->strokeColor = strokeColor;
  fp->strokeAlpha = strokeAlpha;
  fp->fillColor = fillColor;
  fp->fillAlpha = fillAlpha;
  fp->trimStart = trimStart;
  fp->trimEnd = trimEnd;
  fp->trimOffset = trimOffset;
  fp->strokeMiter = strokeMiter;
  fp->strokeLineCap = strokeCap;
  fp->strokeLineJoin = strokeJoin;
  fp->fillType = fillType;
}
// FullPath getters
float VD_nGetStrokeWidth(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? fp->strokeWidth : 0;
}
jint VD_nGetStrokeColor(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? static_cast<jint>(fp->strokeColor) : 0;
}
float VD_nGetStrokeAlpha(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? fp->strokeAlpha : 1;
}
jint VD_nGetFillColor(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? static_cast<jint>(fp->fillColor) : 0;
}
float VD_nGetFillAlpha(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? fp->fillAlpha : 1;
}
float VD_nGetTrimPathStart(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? fp->trimStart : 0;
}
float VD_nGetTrimPathEnd(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? fp->trimEnd : 1;
}
float VD_nGetTrimPathOffset(JNIEnv*, jclass, jlong p) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  return fp ? fp->trimOffset : 0;
}
jboolean VD_nGetFullPathProperties(JNIEnv* env,
                                   jclass,
                                   jlong p,
                                   jbyteArray outProps,
                                   jint length) {
  auto* fp = reinterpret_cast<VDFullPath*>(p);
  if (fp == nullptr)
    return JNI_FALSE;
  int32_t buf[12];
  auto putF = [&](int i, float v) { std::memcpy(&buf[i], &v, 4); };
  putF(0, fp->strokeWidth);
  buf[1] = static_cast<int32_t>(fp->strokeColor);
  putF(2, fp->strokeAlpha);
  buf[3] = static_cast<int32_t>(fp->fillColor);
  putF(4, fp->fillAlpha);
  putF(5, fp->trimStart);
  putF(6, fp->trimEnd);
  putF(7, fp->trimOffset);
  buf[8] = fp->strokeLineCap;
  buf[9] = fp->strokeLineJoin;
  putF(10, fp->strokeMiter);
  buf[11] = fp->fillType;
  const jsize avail = env->GetArrayLength(outProps);
  const jsize count =
      std::min<jsize>(std::min<jsize>(length, avail), sizeof(buf));
  env->SetByteArrayRegion(outProps, 0, count,
                          reinterpret_cast<const jbyte*>(buf));
  return JNI_TRUE;
}

// Group property setters/getters
#define VDGP(ptr)                            \
  auto* g = reinterpret_cast<VDGroup*>(ptr); \
  if (g == nullptr)                          \
  return
void VD_nSetRotation(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->rotate = v;
}
void VD_nSetPivotX(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->pivotX = v;
}
void VD_nSetPivotY(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->pivotY = v;
}
void VD_nSetScaleX(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->scaleX = v;
}
void VD_nSetScaleY(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->scaleY = v;
}
void VD_nSetTranslateX(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->translateX = v;
}
void VD_nSetTranslateY(JNIEnv*, jclass, jlong p, jfloat v) {
  VDGP(p);
  g->translateY = v;
}
void VD_nUpdateGroupProperties(JNIEnv*,
                               jclass,
                               jlong p,
                               jfloat rotate,
                               jfloat pivotX,
                               jfloat pivotY,
                               jfloat scaleX,
                               jfloat scaleY,
                               jfloat translateX,
                               jfloat translateY) {
  VDGP(p);
  g->rotate = rotate;
  g->pivotX = pivotX;
  g->pivotY = pivotY;
  g->scaleX = scaleX;
  g->scaleY = scaleY;
  g->translateX = translateX;
  g->translateY = translateY;
}
float VD_nGetRotation(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->rotate : 0;
}
float VD_nGetPivotX(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->pivotX : 0;
}
float VD_nGetPivotY(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->pivotY : 0;
}
float VD_nGetScaleX(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->scaleX : 1;
}
float VD_nGetScaleY(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->scaleY : 1;
}
float VD_nGetTranslateX(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->translateX : 0;
}
float VD_nGetTranslateY(JNIEnv*, jclass, jlong p) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  return g ? g->translateY : 0;
}
jboolean VD_nGetGroupProperties(JNIEnv* env,
                                jclass,
                                jlong p,
                                jfloatArray out,
                                jint length) {
  auto* g = reinterpret_cast<VDGroup*>(p);
  if (g == nullptr)
    return JNI_FALSE;
  const float f[7] = {g->rotate, g->pivotX,     g->pivotY,    g->scaleX,
                      g->scaleY, g->translateX, g->translateY};
  const jsize count =
      std::min<jsize>(std::min<jsize>(length, env->GetArrayLength(out)), 7);
  env->SetFloatArrayRegion(out, 0, count, f);
  return JNI_TRUE;
}

// The draw: render the tree directly onto the (GPU) canvas, scaled from the SVG
// viewport to the destination bounds, with root alpha + color filter in a
// layer.
jint VD_nDraw(JNIEnv* env,
              jclass,
              jlong treePtr,
              jlong canvasPtr,
              jlong colorFilterPtr,
              jobject boundsRect,
              jboolean needsMirroring,
              jboolean /*canReuseCache*/) {
  auto* tree = reinterpret_cast<VDTree*>(treePtr);
  auto* canvas = canvas_sk(canvasPtr);
  if (tree == nullptr || canvas == nullptr || !tree->root ||
      boundsRect == nullptr)
    return 0;

  static jfieldID f_left = nullptr, f_top = nullptr, f_right = nullptr,
                  f_bottom = nullptr;
  if (f_left == nullptr) {
    jclass rc = env->GetObjectClass(boundsRect);
    f_left = env->GetFieldID(rc, "left", "I");
    f_top = env->GetFieldID(rc, "top", "I");
    f_right = env->GetFieldID(rc, "right", "I");
    f_bottom = env->GetFieldID(rc, "bottom", "I");
  }
  const float l = env->GetIntField(boundsRect, f_left);
  const float t = env->GetIntField(boundsRect, f_top);
  const float r = env->GetIntField(boundsRect, f_right);
  const float b = env->GetIntField(boundsRect, f_bottom);
  const float w = r - l, h = b - t;
  if (w <= 0 || h <= 0)
    return 0;
  const float vw = tree->viewportW > 0 ? tree->viewportW : w;
  const float vh = tree->viewportH > 0 ? tree->viewportH : h;

  SkAutoCanvasRestore acr(canvas, true);
  canvas->translate(l, t);
  if (needsMirroring) {
    canvas->translate(w, 0);
    canvas->scale(-1.0f, 1.0f);
  }

  auto* colorFilter = reinterpret_cast<SkColorFilter*>(colorFilterPtr);
  const bool useLayer = tree->rootAlpha < 1.0f || colorFilter != nullptr;
  if (useLayer) {
    SkPaint layerPaint;
    layerPaint.setAlphaf(tree->rootAlpha);
    if (colorFilter != nullptr)
      layerPaint.setColorFilter(sk_ref_sp(colorFilter));
    canvas->saveLayer(nullptr, &layerPaint);
  }
  canvas->scale(w / vw, h / vh);
  tree->root->draw(canvas, tree->antiAlias);
  if (useLayer)
    canvas->restore();
  return static_cast<jint>(w * h);
}

// ── Region (android.graphics.Region)
// ──────────────────────────────────────────── Backed by SkRegion. Region.Op
// ordinals match SkRegion::Op (DIFFERENCE=0, INTERSECT, UNION, XOR,
// REVERSE_DIFFERENCE, REPLACE). Used by Material MaterialShapeDrawable.
SkRegion* region_of(JNIEnv* env, jobject obj) {
  static jfieldID fid = nullptr;
  if (obj == nullptr)
    return nullptr;
  if (fid == nullptr)
    fid = env->GetFieldID(env->GetObjectClass(obj), "mNativeRegion", "J");
  return reinterpret_cast<SkRegion*>(env->GetLongField(obj, fid));
}
void rect_to_java(JNIEnv* env, jobject rect, const SkIRect& r) {
  static jfieldID fl = nullptr, ft, fr, fb;
  if (fl == nullptr) {
    jclass c = env->GetObjectClass(rect);
    fl = env->GetFieldID(c, "left", "I");
    ft = env->GetFieldID(c, "top", "I");
    fr = env->GetFieldID(c, "right", "I");
    fb = env->GetFieldID(c, "bottom", "I");
  }
  env->SetIntField(rect, fl, r.fLeft);
  env->SetIntField(rect, ft, r.fTop);
  env->SetIntField(rect, fr, r.fRight);
  env->SetIntField(rect, fb, r.fBottom);
}
jlong Region_nativeConstructor(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new SkRegion());
}
void Region_nativeDestructor(JNIEnv*, jclass, jlong r) {
  delete reinterpret_cast<SkRegion*>(r);
}
void Region_nativeSetRegion(JNIEnv*, jclass, jlong dst, jlong src) {
  auto* d = reinterpret_cast<SkRegion*>(dst);
  auto* s = reinterpret_cast<SkRegion*>(src);
  if (d != nullptr && s != nullptr)
    *d = *s;
}
jboolean Region_nativeSetRect(JNIEnv*,
                              jclass,
                              jlong r,
                              jint l,
                              jint t,
                              jint ri,
                              jint b) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  return (d != nullptr && d->setRect(SkIRect::MakeLTRB(l, t, ri, b)))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean Region_nativeSetPath(JNIEnv*,
                              jclass,
                              jlong r,
                              jlong path,
                              jlong clip) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  auto* p = reinterpret_cast<SkPath*>(path);
  auto* c = reinterpret_cast<SkRegion*>(clip);
  if (d == nullptr || p == nullptr || c == nullptr)
    return JNI_FALSE;
  return d->setPath(*p, *c) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_nativeGetBounds(JNIEnv* env, jclass, jlong r, jobject rect) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  if (d == nullptr)
    return JNI_FALSE;
  rect_to_java(env, rect, d->getBounds());
  return d->isEmpty() ? JNI_FALSE : JNI_TRUE;
}
jboolean Region_nativeGetBoundaryPath(JNIEnv*, jclass, jlong r, jlong path) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  auto* p = reinterpret_cast<SkPath*>(path);
  return (d != nullptr && p != nullptr && d->getBoundaryPath(p)) ? JNI_TRUE
                                                                 : JNI_FALSE;
}
jboolean Region_nativeOpIIIII(JNIEnv*,
                              jclass,
                              jlong r,
                              jint l,
                              jint t,
                              jint ri,
                              jint b,
                              jint op) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  return (d != nullptr &&
          d->op(SkIRect::MakeLTRB(l, t, ri, b), static_cast<SkRegion::Op>(op)))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean Region_nativeOpRectRegion(JNIEnv* env,
                                   jclass,
                                   jlong r,
                                   jobject rect,
                                   jlong region,
                                   jint op) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  auto* rgn = reinterpret_cast<SkRegion*>(region);
  if (d == nullptr || rgn == nullptr)
    return JNI_FALSE;
  static jfieldID fl = nullptr, ft, fr, fb;
  if (fl == nullptr) {
    jclass c = env->GetObjectClass(rect);
    fl = env->GetFieldID(c, "left", "I");
    ft = env->GetFieldID(c, "top", "I");
    fr = env->GetFieldID(c, "right", "I");
    fb = env->GetFieldID(c, "bottom", "I");
  }
  const SkIRect ir =
      SkIRect::MakeLTRB(env->GetIntField(rect, fl), env->GetIntField(rect, ft),
                        env->GetIntField(rect, fr), env->GetIntField(rect, fb));
  return d->op(ir, *rgn, static_cast<SkRegion::Op>(op)) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_nativeOpRegionRegion(JNIEnv*,
                                     jclass,
                                     jlong r,
                                     jlong a,
                                     jlong b,
                                     jint op) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  auto* ra = reinterpret_cast<SkRegion*>(a);
  auto* rb = reinterpret_cast<SkRegion*>(b);
  if (d == nullptr || ra == nullptr || rb == nullptr)
    return JNI_FALSE;
  return d->op(*ra, *rb, static_cast<SkRegion::Op>(op)) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_nativeEquals(JNIEnv*, jclass, jlong a, jlong b) {
  auto* ra = reinterpret_cast<SkRegion*>(a);
  auto* rb = reinterpret_cast<SkRegion*>(b);
  return (ra != nullptr && rb != nullptr && *ra == *rb) ? JNI_TRUE : JNI_FALSE;
}
jstring Region_nativeToString(JNIEnv* env, jclass, jlong r) {
  auto* d = reinterpret_cast<SkRegion*>(r);
  if (d == nullptr)
    return env->NewStringUTF("Region(null)");
  const SkIRect& b = d->getBounds();
  char buf[96];
  std::snprintf(buf, sizeof(buf), "Region(%d,%d,%d,%d)", b.fLeft, b.fTop,
                b.fRight, b.fBottom);
  return env->NewStringUTF(buf);
}
jlong Region_nativeCreateFromParcel(JNIEnv*, jclass, jobject) {
  return reinterpret_cast<jlong>(new SkRegion());
}
jboolean Region_nativeWriteToParcel(JNIEnv*, jclass, jlong, jobject) {
  return JNI_FALSE;
}
// Instance methods (read mNativeRegion off the object).
jboolean Region_isEmpty(JNIEnv* env, jobject o) {
  auto* r = region_of(env, o);
  return (r && r->isEmpty()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_isRect(JNIEnv* env, jobject o) {
  auto* r = region_of(env, o);
  return (r && r->isRect()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_isComplex(JNIEnv* env, jobject o) {
  auto* r = region_of(env, o);
  return (r && r->isComplex()) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_contains(JNIEnv* env, jobject o, jint x, jint y) {
  auto* r = region_of(env, o);
  return (r && r->contains(x, y)) ? JNI_TRUE : JNI_FALSE;
}
jboolean Region_quickContains(JNIEnv* env,
                              jobject o,
                              jint l,
                              jint t,
                              jint ri,
                              jint b) {
  auto* r = region_of(env, o);
  return (r && r->quickContains(SkIRect::MakeLTRB(l, t, ri, b))) ? JNI_TRUE
                                                                 : JNI_FALSE;
}
jboolean Region_quickRejectRect(JNIEnv* env,
                                jobject o,
                                jint l,
                                jint t,
                                jint ri,
                                jint b) {
  auto* r = region_of(env, o);
  return (r && r->quickReject(SkIRect::MakeLTRB(l, t, ri, b))) ? JNI_TRUE
                                                               : JNI_FALSE;
}
jboolean Region_quickRejectRegion(JNIEnv* env, jobject o, jobject other) {
  auto* r = region_of(env, o);
  auto* ro = region_of(env, other);
  return (r && ro && r->quickReject(*ro)) ? JNI_TRUE : JNI_FALSE;
}
void Region_translate(JNIEnv* env, jobject o, jint dx, jint dy, jobject dst) {
  auto* r = region_of(env, o);
  if (r == nullptr)
    return;
  r->translate(dx, dy, dst != nullptr ? region_of(env, dst) : r);
}
void Region_scale(JNIEnv* env, jobject o, jfloat scale, jobject dst) {
  auto* r = region_of(env, o);
  if (r == nullptr)
    return;
  SkRegion out;
  for (SkRegion::Iterator it(*r); !it.done(); it.next()) {
    const SkIRect& s = it.rect();
    out.op(SkIRect::MakeLTRB(static_cast<int>(s.fLeft * scale),
                             static_cast<int>(s.fTop * scale),
                             static_cast<int>(s.fRight * scale),
                             static_cast<int>(s.fBottom * scale)),
           SkRegion::kUnion_Op);
  }
  if (auto* d = (dst != nullptr ? region_of(env, dst) : r))
    *d = out;
}

// ── Typeface / Font / FontFamily (android.graphics.Typeface + .fonts.*)
// ────────── Backed by SkTypeface. a4l ships a single bundled font
// (default_typeface); Fonts and FontFamilies loaded from a path/buffer use
// SkTypeface::MakeFromFile/MakeFromData, else fall back to it. Typeface's
// native handle is an SkTypeface* (+1 ref, released by the nativeGetReleaseFunc
// registry). The default typefaces are seeded from Java (HostBootstrap
// .seedTypefaces) since the system font map isn't pushed to a standalone run.
// The font file's bytes, read when Font.getBuffer first asks. A clone shares
// them: Java keeps a clone for as long as the ByteBuffer over them lives.
struct FontBytes {
  std::once_flag once;
  sk_sp<SkData> data;  // null if the typeface has no file to give
  int ttc = 0;
};
struct AclFont {
  sk_sp<SkTypeface> tf;
  std::shared_ptr<FontBytes> bytes = std::make_shared<FontBytes>();
  int weight = 400;
  bool italic = false;
};
struct AclFontFamily {
  std::vector<sk_sp<SkTypeface>> fonts;
};

const FontBytes& font_bytes(const AclFont& f) {
  FontBytes& b = *f.bytes;
  std::call_once(b.once, [&] {
    if (!f.tf)
      return;
    const std::unique_ptr<SkStreamAsset> s = f.tf->openStream(&b.ttc);
    if (s && s->getLength() > 0)
      b.data = SkData::MakeFromStream(s.get(), s->getLength());
  });
  return b;
}

// The release funcs run from the framework's NativeAllocationRegistry, i.e. on
// a handle the framework believes is live. Validate anyway and drop the
// registration first, so a foreign or double-freed pointer is ignored rather
// than unref'd/deleted.
void free_typeface(void* p) {
  if (!HandleTable::holds(p, HandleKind::kTypeface))
    return;
  HandleTable::forget(p);
  SkSafeUnref(reinterpret_cast<SkTypeface*>(p));
}
void free_font(void* p) {
  if (!HandleTable::holds(p, HandleKind::kFont))
    return;
  HandleTable::forget(p);
  delete reinterpret_cast<AclFont*>(p);
}
void free_fontfamily(void* p) {
  if (!HandleTable::holds(p, HandleKind::kFontFamily))
    return;
  HandleTable::forget(p);
  delete reinterpret_cast<AclFontFamily*>(p);
}

// android.graphics.fonts.Font$Builder
//
// ABI: the natives below follow whatever the framework declares. The font
// classes annotate most of their natives @CriticalNative, which means ART
// passes ONLY the declared arguments — no JNIEnv*, no jclass. Declaring such a
// native the normal way makes every argument land one or two registers off, so
// the "handle" read is whatever happened to be in that register (a stack
// address, an interior pointer) and dereferencing it is undefined. That is
// exactly what crashed Typeface.nativeGetStyle and Font.nGetPackedStyle.
// @FastNative, by contrast, keeps the normal signature. Cross-check against
// frameworks/base/graphics/java/android/graphics/{Typeface,
// fonts/Font,fonts/FontFamily}.java before adding or changing one here.
jlong FontBuilder_nInitBuilder(JNIEnv*, jclass) {
  return handle_mint(new AclFont(), HandleKind::kFont);
}
void FontBuilder_nAddAxis(jlong, jint, jfloat) {}  // @CriticalNative
jlong FontBuilder_nBuild(JNIEnv* env,
                         jclass,
                         jlong builder,
                         jobject buffer,
                         jstring path,
                         jstring /*localeList*/,
                         jint weight,
                         jboolean italic,
                         jint ttc) {
  auto* f = handle_checked<AclFont>(builder, HandleKind::kFont,
                                    "Font$Builder.nBuild");
  const bool fresh =
      f == nullptr;  // no usable builder handle — build a Font from scratch
  if (fresh)
    f = new AclFont();
  sk_sp<SkTypeface> tf;
  if (path != nullptr) {
    const char* s = env->GetStringUTFChars(path, nullptr);
    if (s != nullptr) {
      tf = SkTypeface::MakeFromFile(s, ttc);
      env->ReleaseStringUTFChars(path, s);
    }
  }
  if (!tf && buffer != nullptr) {
    void* addr = env->GetDirectBufferAddress(buffer);
    const jlong cap = env->GetDirectBufferCapacity(buffer);
    if (addr != nullptr && cap > 0)
      tf = SkTypeface::MakeFromData(
          SkData::MakeWithCopy(addr, static_cast<size_t>(cap)), ttc);
  }
  if (!tf)
    tf = default_typeface();
  f->tf = tf;
  f->weight = weight;
  f->italic = italic;
  return fresh ? handle_mint(f, HandleKind::kFont) : reinterpret_cast<jlong>(f);
}
jlong FontBuilder_nGetReleaseNativeFont() {
  return reinterpret_cast<jlong>(&free_font);
}  // @CriticalNative
// @FastNative — normal signature.
jlong FontBuilder_nClone(JNIEnv*,
                         jclass,
                         jlong fontPtr,
                         jlong,
                         jint weight,
                         jboolean italic,
                         jint) {
  auto* src = handle_checked<AclFont>(fontPtr, HandleKind::kFont,
                                      "Font$Builder.nClone");
  auto* f = new AclFont();
  f->tf = src != nullptr ? src->tf : default_typeface();
  if (src != nullptr)
    f->bytes = src->bytes;
  f->weight = weight;
  f->italic = italic;
  return handle_mint(f, HandleKind::kFont);
}
// android.graphics.fonts.FontFamily$Builder
jlong FontFamilyBuilder_nInitBuilder(JNIEnv*, jclass) {
  return handle_mint(new AclFontFamily(), HandleKind::kFontFamily);
}
void FontFamilyBuilder_nAddFont(jlong builder,
                                jlong fontPtr) {  // @CriticalNative
  auto* fam = handle_checked<AclFontFamily>(builder, HandleKind::kFontFamily,
                                            "FontFamily$Builder.nAddFont");
  auto* f = handle_checked<AclFont>(fontPtr, HandleKind::kFont,
                                    "FontFamily$Builder.nAddFont");
  if (fam != nullptr && f != nullptr)
    fam->fonts.push_back(f->tf);
}
jlong FontFamilyBuilder_nBuild(JNIEnv*,
                               jclass,
                               jlong builder,
                               jstring,
                               jint,
                               jboolean) {
  return builder;
}
jlong FontFamilyBuilder_nGetReleaseNativeFamily() {
  return reinterpret_cast<jlong>(&free_fontfamily);
}  // @CriticalNative
// android.graphics.fonts.FontFamily
jint FontFamily_nGetFontSize(jlong fam) {  // @CriticalNative
  auto* f = handle_checked<AclFontFamily>(fam, HandleKind::kFontFamily,
                                          "FontFamily.nGetFontSize");
  return f != nullptr ? static_cast<jint>(f->fonts.size()) : 0;
}
jlong FontFamily_nGetFont(jlong fam, jint i) {  // @CriticalNative
  auto* f = handle_checked<AclFontFamily>(fam, HandleKind::kFontFamily,
                                          "FontFamily.nGetFont");
  if (f == nullptr || i < 0 || i >= static_cast<jint>(f->fonts.size()))
    return 0;
  auto* out = new AclFont();
  out->tf = f->fonts[i];
  return handle_mint(out, HandleKind::kFont);
}
jstring FontFamily_nGetLangTags(JNIEnv* env, jclass, jlong) {
  return env->NewStringUTF("");
}  // @FastNative
jint FontFamily_nGetVariant(jlong) {
  return 0;
}  // @CriticalNative
// android.graphics.fonts.Font (the immutable Font; native instance is an
// AclFont*).
jlong Font_nGetReleaseNativeFont() {
  return reinterpret_cast<jlong>(&free_font);
}  // @CriticalNative
jlong Font_nCloneFont(jlong p) {  // @CriticalNative
  auto* s = handle_checked<AclFont>(p, HandleKind::kFont, "Font.nCloneFont");
  auto* f = new AclFont();
  if (s != nullptr) {
    f->tf = s->tf;
    f->bytes = s->bytes;
    f->weight = s->weight;
    f->italic = s->italic;
  }
  return handle_mint(f, HandleKind::kFont);
}
// The Font.getStyle() path — @CriticalNative, and one of the two observed
// SIGSEGVs.
jint Font_nGetPackedStyle(jlong p) {
  auto* f =
      handle_checked<AclFont>(p, HandleKind::kFont, "Font.nGetPackedStyle");
  if (f == nullptr)
    return 400;  // FontStyle.FONT_WEIGHT_NORMAL, upright
  return (f->weight & 0xFFFF) | (f->italic ? (1 << 16) : 0);
}
jint Font_nGetIndex(jlong p) {
  auto* f = handle_checked<AclFont>(p, HandleKind::kFont, "Font.nGetIndex");
  return f != nullptr ? font_bytes(*f).ttc : 0;
}  // @CriticalNative
jint Font_nGetAxisCount(jlong) {
  return 0;
}  // @CriticalNative
jlong Font_nGetAxisInfo(jlong, jint) {
  return 0;
}  // @CriticalNative
jstring Font_nGetFontPath(JNIEnv* env, jclass, jlong) {
  return env->NewStringUTF("");
}  // @FastNative
jstring Font_nGetLocaleList(JNIEnv* env, jclass, jlong) {
  return env->NewStringUTF("");
}  // @FastNative
// Fonts of one id have the same file: Font.equals does not compare their bytes.
jint Font_nGetSourceId(jlong p) {
  auto* f = handle_checked<AclFont>(p, HandleKind::kFont, "Font.nGetSourceId");
  return f != nullptr && f->tf ? static_cast<jint>(f->tf->uniqueID()) : 0;
}  // @CriticalNative
jlong Font_nGetMinikinFontPtr(jlong p) {  // @CriticalNative
  // a4l has no minikin; the AclFont doubles as the "minikin font". Hand back
  // only a handle we minted, so a foreign long cannot be laundered into one
  // that later passes validation.
  return handle_checked<AclFont>(p, HandleKind::kFont,
                                 "Font.nGetMinikinFontPtr") != nullptr
             ? p
             : 0;
}
jlongArray Font_nGetAvailableFontSet(JNIEnv*, jclass) {
  return nullptr;
}  // @FastNative
// Never null for a live Font: Font.getBuffer registers what it gets, and throws
// on null. A typeface with no file to give has an empty buffer.
jobject Font_nNewByteBuffer(JNIEnv* env, jclass, jlong p) {
  auto* f =
      handle_checked<AclFont>(p, HandleKind::kFont, "Font.nNewByteBuffer");
  static char none = 0;
  const SkData* d = f != nullptr ? font_bytes(*f).data.get() : nullptr;
  if (d == nullptr)
    return env->NewDirectByteBuffer(&none, 0);
  // Java hands it on read-only.
  return env->NewDirectByteBuffer(const_cast<void*>(d->data()),
                                  static_cast<jlong>(d->size()));
}  // @FastNative
jlong Font_nGetBufferAddress(jlong p) {
  auto* f =
      handle_checked<AclFont>(p, HandleKind::kFont, "Font.nGetBufferAddress");
  const SkData* d = f != nullptr ? font_bytes(*f).data.get() : nullptr;
  return d != nullptr ? reinterpret_cast<jlong>(d->data()) : 0;
}  // @CriticalNative
jfloat Font_nGetGlyphBounds(JNIEnv*, jclass, jlong, jint, jlong, jobject) {
  return 0;
}
jfloat Font_nGetFontMetrics(JNIEnv*, jclass, jlong, jlong, jobject) {
  return 0;
}

// android.graphics.Typeface — handle is SkTypeface* (+1 ref).
jint sk_typeface_style(const SkFontStyle& s) {
  const bool bold = s.weight() >= SkFontStyle::kBold_Weight;
  const bool italic = s.slant() != SkFontStyle::kUpright_Slant;
  return (bold ? 1 : 0) |
         (italic ? 2 : 0);  // NORMAL=0, BOLD=1, ITALIC=2, BOLD_ITALIC=3
}
// Derive a new Typeface handle from an existing one. The extra Skia ref gets
// its own registration (same address, count+1) so the two Java Typefaces are
// freed independently.
jlong typeface_ref(SkTypeface* t) {
  if (t != nullptr) {
    SkSafeRef(t);
    return handle_mint(t, HandleKind::kTypeface);
  }
  return handle_mint(default_typeface().release(), HandleKind::kTypeface);
}
// The jlong-taking natives all resolve their argument through this, never a raw
// cast.
SkTypeface* typeface_arg(jlong ni, const char* who) {
  return handle_checked<SkTypeface>(ni, HandleKind::kTypeface, who);
}
jlong Typeface_nativeGetReleaseFunc() {
  return reinterpret_cast<jlong>(&free_typeface);
}  // @CriticalNative
jlong Typeface_nativeCreateFromArray(JNIEnv* env,
                                     jclass,
                                     jlongArray families,
                                     jlong,
                                     jint,
                                     jint) {
  sk_sp<SkTypeface> tf;
  if (families != nullptr && env->GetArrayLength(families) > 0) {
    jlong first = 0;
    env->GetLongArrayRegion(families, 0, 1, &first);
    if (auto* fam = handle_checked<AclFontFamily>(
            first, HandleKind::kFontFamily, "Typeface.nativeCreateFromArray");
        fam != nullptr && !fam->fonts.empty())
      tf = fam->fonts[0];
  }
  if (!tf)
    tf = default_typeface();
  return handle_mint(tf.release(), HandleKind::kTypeface);
}
jlong Typeface_nativeCreateFromTypeface(JNIEnv*, jclass, jlong ni, jint) {
  return typeface_ref(typeface_arg(ni, "Typeface.nativeCreateFromTypeface"));
}
jlong Typeface_nativeCreateFromTypefaceWithExactStyle(JNIEnv*,
                                                      jclass,
                                                      jlong ni,
                                                      jint,
                                                      jboolean) {
  return typeface_ref(
      typeface_arg(ni, "Typeface.nativeCreateFromTypefaceWithExactStyle"));
}
jlong Typeface_nativeCreateFromTypefaceWithVariation(JNIEnv*,
                                                     jclass,
                                                     jlong ni,
                                                     jobject) {
  return typeface_ref(
      typeface_arg(ni, "Typeface.nativeCreateFromTypefaceWithVariation"));
}
jlong Typeface_nativeCreateWeightAlias(JNIEnv*, jclass, jlong ni, jint) {
  return typeface_ref(typeface_arg(ni, "Typeface.nativeCreateWeightAlias"));
}
jintArray Typeface_nativeGetSupportedAxes(JNIEnv*, jclass, jlong) {
  return nullptr;
}
void Typeface_nativeSetDefault(jlong) {}  // @CriticalNative
// Typeface.<init> calls this on every Typeface — @CriticalNative, and the first
// observed SIGSEGV. Unknown handle => Typeface.NORMAL.
jint Typeface_nativeGetStyle(jlong ni) {
  auto* t = typeface_arg(ni, "Typeface.nativeGetStyle");
  return t != nullptr ? sk_typeface_style(t->fontStyle()) : 0;
}
jint Typeface_nativeGetWeight(jlong ni) {  // @CriticalNative
  auto* t = typeface_arg(ni, "Typeface.nativeGetWeight");
  return t != nullptr ? t->fontStyle().weight() : 400;
}
jint Typeface_nativeGetFamilySize(jlong) {
  return 0;
}  // @CriticalNative
jlong Typeface_nativeGetFamily(jlong, jint) {
  return 0;
}  // @CriticalNative
void Typeface_nativeRegisterGenericFamily(JNIEnv*, jclass, jstring, jlong) {}
jint Typeface_nativeWriteTypefaces(JNIEnv*, jclass, jobject, jlongArray) {
  return 0;
}
jlongArray Typeface_nativeReadTypefaces(JNIEnv*, jclass, jobject) {
  return nullptr;
}
void Typeface_nativeForceSetStaticFinalField(JNIEnv* env,
                                             jclass clazz,
                                             jstring name,
                                             jobject value) {
  const char* s = env->GetStringUTFChars(name, nullptr);
  if (s != nullptr) {
    jfieldID f = env->GetStaticFieldID(clazz, s, "Landroid/graphics/Typeface;");
    if (f != nullptr)
      env->SetStaticObjectField(clazz, f, value);
    else
      env->ExceptionClear();
    env->ReleaseStringUTFChars(name, s);
  }
}
void Typeface_nativeAddFontCollections(jlong) {}  // @CriticalNative
void Typeface_nativeWarmUpCache(JNIEnv*, jclass, jstring) {}

// android.graphics.HardwareRenderer — a4l dropped hwui (ADR-4); RT-animation
// and other process-global config natives are accepted no-ops (Compose's
// recomposer toggles them).
void HardwareRenderer_nSetRtAnimationsEnabled(JNIEnv*, jclass, jboolean) {}
// RenderThread animation registration. A RippleDrawable (Material touch
// feedback), circular reveal, and AnimatedVectorDrawable register a
// RenderNodeAnimator with the RootRenderNode so the RT pumps it. a4l has no
// RenderThread pump, so these are no-ops — the animation just does not play.
// Registering them (rather than leaving them unbound) is what keeps
// HardwareRenderer.registerAnimatingRenderNode from throwing
// UnsatisfiedLinkError once its hollow mRootNode is seeded; the throw otherwise
// aborts View.draw for the whole frame every time a button ripple is pending
// (buttons look/act stuck).
void HardwareRenderer_nRegisterAnimatingRenderNode(JNIEnv*,
                                                   jclass,
                                                   jlong,
                                                   jlong) {}
void HardwareRenderer_nRegisterVectorDrawableAnimator(JNIEnv*,
                                                      jclass,
                                                      jlong,
                                                      jlong) {}

// ── android.view.DisplayEventReceiver (synthetic vsync source)
// ─────────────────── The Choreographer's vsync source (normally
// SurfaceFlinger). a4l provides a synthetic one: scheduleVsync dispatches a
// frame with a MONOTONIC timestamp (posted async by the Choreographer's
// FrameHandler, so it runs when the looper is pumped — the present loop).
// Enough for Compose's frame clock / recomposer to initialize. Real vsync via
// wp_presentation is a later refinement.
struct AclVsyncReceiver {
  jobject weakRef;  // global ref to the WeakReference<DisplayEventReceiver>
  bool pending =
      false;  // a scheduleVsync request awaiting delivery (approach A)
};
// Registry of live receivers so acl_deliver_vsync (the Looper-driven present,
// approach A) can fan a compositor-clocked vsync out to whichever
// DisplayEventReceiver(s) asked for one. Access is on the app main thread in
// practice; the mutex guards rare cross-thread create.
static std::vector<AclVsyncReceiver*> g_vsync_receivers;
static std::mutex g_vsync_mutex;
// Legacy default: scheduleVsync dispatches a MONOTONIC-stamped vsync inline
// (self-clocked — what the poll-loop present path relies on). The PresentDriver
// flips this off so vsync is instead *delivered* by acl_deliver_vsync at the
// compositor's wp_presentation cadence.
static bool g_vsync_immediate = true;

jobject make_vsync_event_data(JNIEnv* env) {
  jclass c = env->FindClass("android/view/DisplayEventReceiver$VsyncEventData");
  if (c == nullptr) {
    env->ExceptionClear();
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(c, "<init>", "()V");
  jobject o = ctor != nullptr ? env->NewObject(c, ctor) : nullptr;
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteLocalRef(c);
  return o;
}
// Deliver one vsync (frameTimeNanos) into a receiver's
// DisplayEventReceiver.dispatchVsync, which posts Choreographer.doFrame on the
// main Handler.
static void dispatch_vsync_to(JNIEnv* env,
                              AclVsyncReceiver* r,
                              jlong frameTimeNanos) {
  if (r == nullptr || r->weakRef == nullptr)
    return;
  static jmethodID wrGet = nullptr;
  if (wrGet == nullptr) {
    jclass wrc = env->FindClass("java/lang/ref/Reference");
    wrGet = env->GetMethodID(wrc, "get", "()Ljava/lang/Object;");
    env->DeleteLocalRef(wrc);
  }
  jobject receiver = env->CallObjectMethod(r->weakRef, wrGet);
  if (receiver == nullptr)
    return;
  jclass derc = env->GetObjectClass(receiver);
  jmethodID dispatch = env->GetMethodID(
      derc, "dispatchVsync",
      "(JJILandroid/view/DisplayEventReceiver$VsyncEventData;)V");
  if (dispatch != nullptr) {
    jobject vsync = make_vsync_event_data(env);
    env->CallVoidMethod(receiver, dispatch, frameTimeNanos,
                        static_cast<jlong>(0), static_cast<jint>(1), vsync);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (vsync != nullptr)
      env->DeleteLocalRef(vsync);
  } else {
    env->ExceptionClear();
  }
  env->DeleteLocalRef(derc);
  env->DeleteLocalRef(receiver);
}
jlong DisplayEventReceiver_nativeInit(JNIEnv* env,
                                      jclass,
                                      jobject weakReceiver,
                                      jobject /*mq*/,
                                      jint /*source*/,
                                      jint /*config*/) {
  auto* r = new AclVsyncReceiver();
  r->weakRef = env->NewGlobalRef(weakReceiver);
  {
    std::lock_guard<std::mutex> lk(g_vsync_mutex);
    g_vsync_receivers.push_back(r);
  }
  return reinterpret_cast<jlong>(r);
}
void DisplayEventReceiver_nativeDispose(JNIEnv* env, jclass, jlong ptr) {
  auto* r = reinterpret_cast<AclVsyncReceiver*>(ptr);
  if (r == nullptr)
    return;
  {
    std::lock_guard<std::mutex> lk(g_vsync_mutex);
    g_vsync_receivers.erase(
        std::remove(g_vsync_receivers.begin(), g_vsync_receivers.end(), r),
        g_vsync_receivers.end());
  }
  if (r->weakRef != nullptr)
    env->DeleteGlobalRef(r->weakRef);
  delete r;
}
void DisplayEventReceiver_nativeScheduleVsync(JNIEnv* env, jclass, jlong ptr) {
  auto* r = reinterpret_cast<AclVsyncReceiver*>(ptr);
  if (r == nullptr)
    return;
  r->pending = true;
  if (g_vsync_immediate) {  // legacy self-clocked path: dispatch a MONOTONIC
                            // vsync now
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    r->pending = false;
    dispatch_vsync_to(
        env, r, static_cast<jlong>(ts.tv_sec) * 1000000000LL + ts.tv_nsec);
  }
}
jobject DisplayEventReceiver_nativeGetLatestVsyncEventData(JNIEnv* env,
                                                           jclass,
                                                           jlong) {
  return make_vsync_event_data(env);
}

// ── approach A: compositor-clocked vsync delivery (see
// docs/looper-driven-present.md) ── Deliver a vsync at time `frameTimeNanos`
// (the presentation clock) to every receiver with a pending scheduleVsync
// request → Choreographer.doFrame. Called from the PresentDriver's native tick
// on the app main thread (which owns `env`). Snapshots pending receivers under
// the lock, then dispatches outside it (dispatchVsync re-enters Java).
extern "C" void acl_deliver_vsync(JNIEnv* env, jlong frameTimeNanos) {
  std::vector<AclVsyncReceiver*> pend;
  {
    std::lock_guard<std::mutex> lk(g_vsync_mutex);
    for (auto* r : g_vsync_receivers)
      if (r->pending) {
        r->pending = false;
        pend.push_back(r);
      }
  }
  static const bool diag = std::getenv("ACL_VSYNC_DIAG") != nullptr;
  if (diag) {
    static std::uint64_t n = 0;
    static struct timespec t0{};
    struct timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (t0.tv_sec == 0)
      t0 = now;
    if ((++n % 60) == 1) {
      const double dt =
          (now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec) * 1e-9;
      __android_log_print(
          4, "acl.vsync",
          "delivered %llu vsyncs to %zu receiver(s), %.1f Hz avg",
          static_cast<unsigned long long>(n), pend.size(),
          dt > 0 ? n / dt : 0.0);
    }
  }
  for (auto* r : pend)
    dispatch_vsync_to(env, r, frameTimeNanos);
}
// Any receiver currently has a pending vsync request (the driver only clocks
// when someone — Compose's frame clock or the traversal — actually asked for a
// frame).
extern "C" int acl_vsync_pending() {
  std::lock_guard<std::mutex> lk(g_vsync_mutex);
  for (auto* r : g_vsync_receivers)
    if (r->pending)
      return 1;
  return 0;
}
// Switch vsync from legacy self-clocked (immediate) to delivered mode. The
// PresentDriver calls acl_vsync_set_immediate(0) at startup so frames are paced
// by the compositor instead.
extern "C" void acl_vsync_set_immediate(int on) {
  g_vsync_immediate = (on != 0);
}

// ── android.graphics.Interpolator (keyframe interpolator) ──────────────────
// What android.graphics.Interpolator documents: up to frameCount keyframes,
// each a time (uptimeMillis) and valueCount values, with an optional cubic
// Bezier blend [x1, y1, x2, y2] for the move to the next keyframe (linear
// [0, 0, 1, 1] when none); a repeat count, which may be fractional, and a
// mirror flag. timeToValues answers 0 NORMAL inside the key times,
// 1 FREEZE_START before the first and 2 FREEZE_END after the last repeat, and
// writes the values in every case. View fades its scrollbars with one, and
// stops redrawing them when it answers FREEZE_END: a constant NORMAL kept every
// list redrawing at every frame, its scrollbars never faded.
struct AclInterpolator {
  struct Key {
    bool set = false;
    int msec = 0;
    std::vector<float> values;
    float blend[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  };
  int valueCount = 1;
  std::vector<Key> keys;
  float repeat = 1.0f;
  bool mirror = false;

  void reset(int values, int frames) {
    valueCount = values > 0 ? values : 1;
    keys.assign(frames > 0 ? static_cast<size_t>(frames) : 1, Key{});
    repeat = 1.0f;
    mirror = false;
  }
};

// y at x on the cubic Bezier from (0, 0) to (1, 1) through (b[0], b[1]) and
// (b[2], b[3]); x(t) rises with t for control x in [0, 1], so bisect for t.
float interpolator_blend(const float b[4], float x) {
  if (b[0] == 0.0f && b[1] == 0.0f && b[2] == 1.0f && b[3] == 1.0f)
    return x;
  const auto bez = [](float p1, float p2, float t) {
    const float u = 1.0f - t;
    return 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t;
  };
  float lo = 0.0f, hi = 1.0f, t = x;
  for (int i = 0; i < 24; ++i) {
    t = 0.5f * (lo + hi);
    if (bez(b[0], b[2], t) < x)
      lo = t;
    else
      hi = t;
  }
  return bez(b[1], b[3], t);
}

jlong Interpolator_nativeConstructor(JNIEnv*,
                                     jclass,
                                     jint valueCount,
                                     jint frameCount) {
  auto* it = new AclInterpolator();
  it->reset(valueCount, frameCount);
  return reinterpret_cast<jlong>(it);
}
void Interpolator_nativeDestructor(JNIEnv*, jclass, jlong p) {
  delete reinterpret_cast<AclInterpolator*>(p);
}
void Interpolator_nativeReset(JNIEnv*,
                              jclass,
                              jlong p,
                              jint valueCount,
                              jint frameCount) {
  if (auto* it = reinterpret_cast<AclInterpolator*>(p))
    it->reset(valueCount, frameCount);
}
void Interpolator_nativeSetKeyFrame(JNIEnv* env,
                                    jclass,
                                    jlong p,
                                    jint index,
                                    jint msec,
                                    jfloatArray values,
                                    jfloatArray blend) {
  auto* it = reinterpret_cast<AclInterpolator*>(p);
  if (it == nullptr || values == nullptr || index < 0 ||
      static_cast<size_t>(index) >= it->keys.size())
    return;
  AclInterpolator::Key& k = it->keys[static_cast<size_t>(index)];
  k.set = true;
  k.msec = msec;
  const jsize n = std::min<jsize>(env->GetArrayLength(values), it->valueCount);
  k.values.assign(static_cast<size_t>(n > 0 ? n : 0), 0.0f);
  if (n > 0)
    env->GetFloatArrayRegion(values, 0, n, k.values.data());
  const float linear[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  std::copy(linear, linear + 4, k.blend);
  if (blend != nullptr && env->GetArrayLength(blend) >= 4)
    env->GetFloatArrayRegion(blend, 0, 4, k.blend);
}
void Interpolator_nativeSetRepeatMirror(JNIEnv*,
                                        jclass,
                                        jlong p,
                                        jfloat repeatCount,
                                        jboolean mirror) {
  if (auto* it = reinterpret_cast<AclInterpolator*>(p)) {
    it->repeat = repeatCount >= 0.0f ? repeatCount : 0.0f;
    it->mirror = mirror != JNI_FALSE;
  }
}
jint Interpolator_nativeTimeToValues(JNIEnv* env,
                                     jclass,
                                     jlong p,
                                     jint msec,
                                     jfloatArray values) {
  auto* it = reinterpret_cast<AclInterpolator*>(p);
  if (it == nullptr)
    return 0;
  std::vector<const AclInterpolator::Key*> k;
  for (const auto& key : it->keys)
    if (key.set)
      k.push_back(&key);
  if (k.empty())
    return 0;  // nothing to interpolate; the values are left as they are
  std::vector<float> out(static_cast<size_t>(it->valueCount), 0.0f);
  const auto take = [&](const AclInterpolator::Key& a) {
    for (size_t i = 0; i < out.size() && i < a.values.size(); ++i)
      out[i] = a.values[i];
  };
  jint result = 0;
  const int first = k.front()->msec;
  const int last = k.back()->msec;
  const double dur = static_cast<double>(last) - first;
  if (msec < first) {
    take(*k.front());
    result = 1;
  } else if (k.size() == 1 || dur <= 0.0) {
    take(*k.back());
    result = msec > last ? 2 : 0;
  } else {
    // Where msec falls in the run of repeats, folded back into one pass over
    // the keys (reversed on odd passes when mirrored).
    const double total = dur * it->repeat;
    double off = static_cast<double>(msec) - first;
    if (off > total) {
      off = total;
      result = 2;
    }
    double pass = std::floor(off / dur);
    double within = off - pass * dur;
    if (pass > 0.0 && within == 0.0 && off == total) {
      pass -= 1.0;  // the end of a pass, not the start of the next
      within = dur;
    }
    if (it->mirror && std::fmod(pass, 2.0) == 1.0)
      within = dur - within;
    const double at = first + within;
    size_t i = 0;
    while (i + 2 < k.size() && at >= k[i + 1]->msec)
      ++i;
    const AclInterpolator::Key& a = *k[i];
    const AclInterpolator::Key& b = *k[i + 1];
    const double span = static_cast<double>(b.msec) - a.msec;
    float f = span > 0.0 ? static_cast<float>((at - a.msec) / span) : 1.0f;
    f = interpolator_blend(a.blend, std::clamp(f, 0.0f, 1.0f));
    for (size_t v = 0; v < out.size(); ++v) {
      const float va = v < a.values.size() ? a.values[v] : 0.0f;
      const float vb = v < b.values.size() ? b.values[v] : 0.0f;
      out[v] = va + (vb - va) * f;
    }
  }
  if (values != nullptr) {
    const jsize n = std::min<jsize>(env->GetArrayLength(values),
                                    static_cast<jsize>(out.size()));
    env->SetFloatArrayRegion(values, 0, n, out.data());
  }
  return result;
}

// com.android.internal.util.VirtualRefBasePtr — the tiny ref-counting wrapper
// Java uses for the VectorDrawable tree (normally in libhwui). Drives our
// VirtualLightRefBase.
void VirtualRefBasePtr_nIncStrong(JNIEnv*, jclass, jlong ptr) {
  if (auto* r = reinterpret_cast<VirtualLightRefBase*>(ptr))
    r->incStrong(nullptr);
}
void VirtualRefBasePtr_nDecStrong(JNIEnv*, jclass, jlong ptr) {
  if (auto* r = reinterpret_cast<VirtualLightRefBase*>(ptr))
    r->decStrong(nullptr);
}

// ── android.graphics.ImageDecoder (Skia SkAndroidCodec)
// ────────────────────────── The modern decode API (API 28+): a
// resource/asset/byte-source ImageView src goes through ImageDecoder → nCreate
// (build a codec) → nDecodeBitmap (decode to a Bitmap). Backed by Skia's
// SkAndroidCodec (libpng/libjpeg/libwebp linked). Enough for static images
// (drawables, layout inflation); animation is a follow-on. The PNG chunk reader
// that captures a .9.png's nine-patch data: the aapt-written "npTc" chunk, and
// the optical ("npLb") and outline ("npOl") insets. Mirrors AOSP's
// NinePatchPeeker (Apache-2.0): readChunk deserializes Res_png_9patch into a
// malloc'd copy the Bitmap chunk is built from, and keeps the insets as aapt
// wrote them, in the host's byte order. Ref-counted (SkPngChunkReader is
// SkRefCnt) so SkCodec can hold it during decode.
class AclNinePatchPeeker : public SkPngChunkReader {
 public:
  ~AclNinePatchPeeker() override { free(patch); }
  bool readChunk(const char tag[], const void* data, size_t length) override {
    if (std::strcmp("npTc", tag) == 0 &&
        length >= sizeof(android::Res_png_9patch)) {
      auto* p = static_cast<android::Res_png_9patch*>(const_cast<void*>(data));
      const size_t sz = p->serializedSize();
      if (length != sz)
        return true;  // malformed; ignore, keep decoding
      auto* copy = static_cast<android::Res_png_9patch*>(std::malloc(sz));
      if (copy == nullptr)
        return true;
      std::memcpy(copy, p, sz);
      android::Res_png_9patch::deserialize(copy);
      copy->fileToDevice();
      std::free(patch);
      patch = copy;
      patch_size = sz;
    } else if (std::strcmp("npLb", tag) == 0 && length == sizeof(optical)) {
      has_insets = true;
      std::memcpy(optical, data, sizeof(optical));
    } else if (std::strcmp("npOl", tag) == 0 && length == 24) {
      // Four insets, the radius as a float, the alpha in an int's low byte.
      const auto* bytes = static_cast<const uint8_t*>(data);
      int32_t alpha = 0;
      has_insets = true;
      std::memcpy(outline, bytes, sizeof(outline));
      std::memcpy(&outline_radius, bytes + 16, sizeof(outline_radius));
      std::memcpy(&alpha, bytes + 20, sizeof(alpha));
      outline_alpha = alpha & 0xff;
    }
    return true;  // keep decoding
  }

  // BitmapFactory's density scaling, carried to the divisions and padding as
  // AOSP's NinePatchPeeker::scale does (Apache-2.0). Each division stays at
  // least one pixel past the one before, and the last one pixel short of the
  // edge, so that no patch comes out empty.
  void scale(float sx, float sy, int width, int height) {
    if (patch == nullptr)
      return;
    if (!SkScalarNearlyEqual(sx, 1.0f)) {
      patch->paddingLeft = static_cast<int>(patch->paddingLeft * sx + 0.5f);
      patch->paddingRight = static_cast<int>(patch->paddingRight * sx + 0.5f);
      scale_divs(patch->getXDivs(), patch->numXDivs, sx, width - 1);
    }
    if (!SkScalarNearlyEqual(sy, 1.0f)) {
      patch->paddingTop = static_cast<int>(patch->paddingTop * sy + 0.5f);
      patch->paddingBottom = static_cast<int>(patch->paddingBottom * sy + 0.5f);
      scale_divs(patch->getYDivs(), patch->numYDivs, sy, height - 1);
    }
  }

  // The NinePatch.InsetStruct a Bitmap keeps (Bitmap.getOpticalInsets, the
  // outline NinePatchDrawable gives), scaled as the bitmap was; null with no
  // insets.
  jobject insets(JNIEnv* env, float decode_scale) const {
    if (!has_insets)
      return nullptr;
    // Looked up once, by whichever decoder thread comes first.
    struct Ctor {
      jclass cls = nullptr;
      jmethodID init = nullptr;
    };
    static const Ctor k = [env] {
      Ctor c;
      if (jclass found =
              env->FindClass("android/graphics/NinePatch$InsetStruct")) {
        c.init = env->GetMethodID(found, "<init>", "(IIIIIIIIFIF)V");
        if (c.init != nullptr)
          c.cls = static_cast<jclass>(env->NewGlobalRef(found));
        env->DeleteLocalRef(found);
      }
      env->ExceptionClear();
      return c;
    }();
    if (k.cls == nullptr)
      return nullptr;
    return env->NewObject(k.cls, k.init, optical[0], optical[1], optical[2],
                          optical[3], outline[0], outline[1], outline[2],
                          outline[3], outline_radius, outline_alpha,
                          decode_scale);
  }

  android::Res_png_9patch* patch = nullptr;
  size_t patch_size = 0;
  bool has_insets = false;
  int32_t optical[4] = {};  // left, top, right, bottom
  int32_t outline[4] = {};
  float outline_radius = 0;
  jint outline_alpha = 0;

 private:
  static void scale_divs(int32_t* divs, int count, float s, int max_value) {
    if (count <= 0)
      return;
    for (int i = 0; i < count; i++) {
      divs[i] = static_cast<int32_t>(divs[i] * s + 0.5f);
      if (i > 0 && divs[i] == divs[i - 1])
        divs[i]++;
    }
    if (divs[count - 1] > max_value) {
      // Slide the last divisions back inside, keeping them apart.
      int highest = max_value;
      for (int i = count - 1; i >= 0; i--) {
        divs[i] = highest;
        if (i > 0 && divs[i] <= divs[i - 1])
          highest = divs[i] - 1;
        else
          break;
      }
    }
  }
};

struct AclImageDecoder {
  std::unique_ptr<SkAndroidCodec> codec;
  int width = 0, height = 0;
  sk_sp<AclNinePatchPeeker>
      peeker;  // holds the npTc chunk when the source is a nine-patch
};
jclass g_imagedecoder_class = nullptr;
jmethodID g_imagedecoder_ctor =
    nullptr;  // private ImageDecoder(long,int,int,boolean,boolean)

// Build the Java ImageDecoder wrapping the encoded `data`; null if it can't be
// decoded. A nine-patch peeker rides the decode so .9.png sources surface their
// stretch/padding data.
jobject make_image_decoder(JNIEnv* env, sk_sp<SkData> data) {
  if (data == nullptr || data->isEmpty())
    return nullptr;
  sk_sp<AclNinePatchPeeker> peeker(new AclNinePatchPeeker());
  SkCodec::Result result = SkCodec::kInternalError;
  std::unique_ptr<SkCodec> c = SkCodec::MakeFromStream(
      SkMemoryStream::Make(data), &result, peeker.get());
  if (c == nullptr)
    return nullptr;
  std::unique_ptr<SkAndroidCodec> acodec =
      SkAndroidCodec::MakeFromCodec(std::move(c));
  if (acodec == nullptr)
    return nullptr;
  auto* d = new AclImageDecoder();
  const SkImageInfo info = acodec->getInfo();
  d->width = info.width();
  d->height = info.height();
  d->codec = std::move(acodec);
  d->peeker = peeker;
  const bool is_nine_patch = peeker->patch != nullptr;
  if (g_imagedecoder_class == nullptr) {
    jclass lc = env->FindClass("android/graphics/ImageDecoder");
    if (lc != nullptr) {
      g_imagedecoder_class = static_cast<jclass>(env->NewGlobalRef(lc));
      g_imagedecoder_ctor =
          env->GetMethodID(g_imagedecoder_class, "<init>", "(JIIZZ)V");
      env->DeleteLocalRef(lc);
    }
  }
  if (g_imagedecoder_class == nullptr || g_imagedecoder_ctor == nullptr) {
    delete d;
    return nullptr;
  }
  return env->NewObject(g_imagedecoder_class, g_imagedecoder_ctor,
                        reinterpret_cast<jlong>(d), d->width, d->height,
                        JNI_FALSE /*animated*/,
                        is_nine_patch ? JNI_TRUE : JNI_FALSE);
}

// nCreate(long asset, boolean, Source): decode from an android::Asset (a
// resource/asset stream).
jobject ImageDecoder_nCreateAsset(JNIEnv* env,
                                  jclass,
                                  jlong asset,
                                  jboolean,
                                  jobject) {
  auto* a = reinterpret_cast<android::Asset*>(asset);
  if (a == nullptr)
    return nullptr;
  const void* buf = a->getBuffer(false);
  const off64_t len = a->getLength();
  if (buf == nullptr || len <= 0)
    return nullptr;
  return make_image_decoder(
      env, SkData::MakeWithCopy(buf, static_cast<size_t>(len)));
}
// nCreate(byte[] data, int offset, int length, boolean, Source).
jobject ImageDecoder_nCreateBytes(JNIEnv* env,
                                  jclass,
                                  jbyteArray data,
                                  jint offset,
                                  jint length,
                                  jboolean,
                                  jobject) {
  if (data == nullptr || length <= 0)
    return nullptr;
  jbyte* p = env->GetByteArrayElements(data, nullptr);
  if (p == nullptr)
    return nullptr;
  sk_sp<SkData> d =
      SkData::MakeWithCopy(p + offset, static_cast<size_t>(length));
  env->ReleaseByteArrayElements(data, p, JNI_ABORT);
  return make_image_decoder(env, d);
}

// nCreate(FileDescriptor fd, long length, boolean, Source): the file's bytes
// from where the descriptor stands, read with pread so the descriptor's own
// position does not move. The caller keeps the descriptor. An app's content
// provider decodes a downloaded picture this way before it hands it on.
jobject ImageDecoder_nCreateFd(JNIEnv* env,
                               jclass,
                               jobject file_descriptor,
                               jlong /*length*/,
                               jboolean,
                               jobject) {
  constexpr size_t kMaxEncoded = 64U * 1024U * 1024U;
  const auto fail = [env](const char* why) -> jobject {
    if (jclass io = env->FindClass("java/io/IOException")) {
      env->ThrowNew(io, why);
      env->DeleteLocalRef(io);
    }
    return nullptr;
  };
  if (file_descriptor == nullptr)
    return fail("no file descriptor");
  jclass fd_class = env->GetObjectClass(file_descriptor);
  jfieldID fd_field = env->GetFieldID(fd_class, "descriptor", "I");
  env->DeleteLocalRef(fd_class);
  if (fd_field == nullptr) {
    env->ExceptionClear();
    return fail("no descriptor in the FileDescriptor");
  }
  const int fd = env->GetIntField(file_descriptor, fd_field);
  const off_t start = fd >= 0 ? ::lseek(fd, 0, SEEK_CUR) : -1;
  if (start < 0)
    return fail("the file descriptor is not seekable");
  std::vector<uint8_t> bytes;
  uint8_t chunk[64 * 1024];
  off_t at = start;
  for (;;) {
    const ssize_t n = ::pread(fd, chunk, sizeof chunk, at);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return fail("the file could not be read");
    }
    if (n == 0)
      break;
    if (bytes.size() + static_cast<size_t>(n) > kMaxEncoded)
      return fail("the file is too large to decode");
    bytes.insert(bytes.end(), chunk, chunk + n);
    at += n;
  }
  if (bytes.empty())
    return fail("the file is empty");
  jobject decoder =
      make_image_decoder(env, SkData::MakeWithCopy(bytes.data(), bytes.size()));
  if (decoder == nullptr && env->ExceptionCheck() == JNI_FALSE)
    return fail("the file is not an image this decoder reads");
  return decoder;
}

// nCreate(InputStream is, byte[] storage, boolean, Source): drain the stream
// (storage is the read buffer) and decode the accumulated bytes.
jobject ImageDecoder_nCreateStream(JNIEnv* env,
                                   jclass,
                                   jobject is,
                                   jbyteArray storage,
                                   jboolean,
                                   jobject) {
  if (is == nullptr || storage == nullptr)
    return nullptr;
  jclass isc = env->GetObjectClass(is);
  jmethodID readM = env->GetMethodID(isc, "read", "([BII)I");
  env->DeleteLocalRef(isc);
  if (readM == nullptr) {
    env->ExceptionClear();
    return nullptr;
  }
  const jsize cap = env->GetArrayLength(storage);
  std::vector<std::uint8_t> buf;
  for (;;) {
    const jint n = env->CallIntMethod(is, readM, storage, 0, cap);
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionClear();
      break;
    }
    if (n <= 0)
      break;
    jbyte* p = env->GetByteArrayElements(storage, nullptr);
    if (p == nullptr)
      break;
    buf.insert(buf.end(), reinterpret_cast<std::uint8_t*>(p),
               reinterpret_cast<std::uint8_t*>(p) + n);
    env->ReleaseByteArrayElements(storage, p, JNI_ABORT);
  }
  if (buf.empty())
    return nullptr;
  return make_image_decoder(env, SkData::MakeWithCopy(buf.data(), buf.size()));
}
// nCreate(ByteBuffer buffer, int position, int limit, boolean, Source): decode
// a direct buffer.
jobject ImageDecoder_nCreateBuffer(JNIEnv* env,
                                   jclass,
                                   jobject buffer,
                                   jint position,
                                   jint limit,
                                   jboolean,
                                   jobject) {
  void* addr = env->GetDirectBufferAddress(buffer);
  if (addr == nullptr || limit <= position)
    return nullptr;
  return make_image_decoder(
      env, SkData::MakeWithCopy(static_cast<std::uint8_t*>(addr) + position,
                                static_cast<size_t>(limit - position)));
}

// nDecodeBitmap(nativePtr, decoder, doPostProcess, width, height, cropRect,
// mutable, allocator,
//   unpremulRequired, conserveMemory, decodeAsAlphaMask, desiredColorSpace,
//   extended) -> Bitmap.
jobject ImageDecoder_nDecodeBitmap(JNIEnv* env,
                                   jclass,
                                   jlong nativePtr,
                                   jobject /*decoder*/,
                                   jboolean /*doPostProcess*/,
                                   jint width,
                                   jint height,
                                   jobject /*cropRect*/,
                                   jboolean isMutable,
                                   jint /*allocator*/,
                                   jboolean /*unpremul*/,
                                   jboolean /*conserve*/,
                                   jboolean /*alphaMask*/,
                                   jlong /*colorSpace*/,
                                   jboolean /*extended*/) {
  auto* d = reinterpret_cast<AclImageDecoder*>(nativePtr);
  if (d == nullptr || !d->codec)
    return nullptr;
  const SkImageInfo nInfo = d->codec->getInfo()
                                .makeColorType(kN32_SkColorType)
                                .makeAlphaType(kPremul_SkAlphaType);
  SkBitmap native;
  if (!native.tryAllocPixels(nInfo))
    return nullptr;
  const SkCodec::Result r =
      d->codec->getAndroidPixels(nInfo, native.getPixels(), native.rowBytes());
  if (r != SkCodec::kSuccess && r != SkCodec::kIncompleteInput)
    return nullptr;
  auto* w = new AclBitmap();
  if (width <= 0 || height <= 0 ||
      (width == nInfo.width() && height == nInfo.height())) {
    w->bitmap = native;
  } else {  // ImageDecoder requested a resize
    const SkImageInfo tInfo = nInfo.makeWH(width, height);
    if (!w->bitmap.tryAllocPixels(tInfo)) {
      delete w;
      return nullptr;
    }
    native.pixmap().scalePixels(w->bitmap.pixmap(),
                                SkSamplingOptions(SkFilterMode::kLinear));
  }
  w->immutable = (isMutable == JNI_FALSE);
  // A nine-patch source: hand the deserialized npTc chunk to the Bitmap so
  // getNinePatchChunk() is non-null and the framework builds a
  // NinePatchDrawable (backgrounds for EditText/Button/…).
  jbyteArray np_chunk = nullptr;
  if (d->peeker && d->peeker->patch != nullptr && d->peeker->patch_size > 0) {
    np_chunk = env->NewByteArray(static_cast<jsize>(d->peeker->patch_size));
    if (np_chunk != nullptr)
      env->SetByteArrayRegion(np_chunk, 0,
                              static_cast<jsize>(d->peeker->patch_size),
                              reinterpret_cast<const jbyte*>(d->peeker->patch));
  }
  jobject np_insets = d->peeker ? d->peeker->insets(env, 1.0f) : nullptr;
  return env->NewObject(g_bitmap_class, g_bitmap_ctor,
                        reinterpret_cast<jlong>(w), w->bitmap.width(),
                        w->bitmap.height(), /*density=*/0,
                        /*requestPremultiplied=*/JNI_TRUE, np_chunk, np_insets);
}

// nGetPadding: the nine-patch content padding (from the npTc chunk), or
// (-1,-1,-1,-1) when the source is not a nine-patch.
void ImageDecoder_nGetPadding(JNIEnv* env,
                              jclass,
                              jlong nativePtr,
                              jobject outRect) {
  if (outRect == nullptr)
    return;
  auto* d = reinterpret_cast<AclImageDecoder*>(nativePtr);
  jint l = -1, t = -1, r = -1, b = -1;
  if (d != nullptr && d->peeker && d->peeker->patch != nullptr) {
    const android::Res_png_9patch* p = d->peeker->patch;
    l = static_cast<jint>(p->paddingLeft);
    t = static_cast<jint>(p->paddingTop);
    r = static_cast<jint>(p->paddingRight);
    b = static_cast<jint>(p->paddingBottom);
  }
  jclass rc = env->GetObjectClass(outRect);
  jmethodID set = env->GetMethodID(rc, "set", "(IIII)V");
  if (set != nullptr)
    env->CallVoidMethod(outRect, set, l, t, r, b);
  env->DeleteLocalRef(rc);
}
void ImageDecoder_nClose(JNIEnv*, jclass, jlong nativePtr) {
  delete reinterpret_cast<AclImageDecoder*>(nativePtr);
}
jobject ImageDecoder_nGetSampledSize(JNIEnv* env,
                                     jclass,
                                     jlong nativePtr,
                                     jint sampleSize) {
  auto* d = reinterpret_cast<AclImageDecoder*>(nativePtr);
  int w = d != nullptr ? d->width : 0, h = d != nullptr ? d->height : 0;
  if (sampleSize > 1) {
    w = (w + sampleSize - 1) / sampleSize;
    h = (h + sampleSize - 1) / sampleSize;
  }
  jclass sz = env->FindClass("android/util/Size");
  if (sz == nullptr)
    return nullptr;
  jmethodID ctor = env->GetMethodID(sz, "<init>", "(II)V");
  jobject o = ctor != nullptr ? env->NewObject(sz, ctor, w, h) : nullptr;
  env->DeleteLocalRef(sz);
  return o;
}

// ── android.graphics.BitmapFactory (classic decode, Skia SkAndroidCodec)
// ───────── The modern ImageDecoder path above is not what most apps use to
// turn a downloaded/asset image into a Bitmap — Glide, Picasso, and framework
// loaders call BitmapFactory.decode{Stream,ByteArray}
// -> nativeDecode*. Without these, every such decode threw UnsatisfiedLinkError
// (F-Droid's app-list icons downloaded fine but never decoded -> Glide
// placeholders). Decode over the same SkAndroidCodec (png/jpeg/webp) as
// ImageDecoder, honoring the Options fields apps actually depend on:
// inJustDecodeBounds (bounds-only probe), inSampleSize (subsample), inMutable,
// inScaled with inDensity, inTargetDensity and inScreenDensity (a resource
// drawn at the screen's density), and out{Width,Height}.
//
// A .9.png gives its Bitmap the nine-patch chunk and insets, and `padding`
// (when the caller passes one) the chunk's padding, or -1 on each side for an
// image that is not a nine-patch. Scaled for density, the chunk's divisions,
// padding and insets are scaled with the pixels, as Android does.
jobject decode_encoded_to_bitmap(JNIEnv* env,
                                 sk_sp<SkData> data,
                                 jobject options,
                                 jobject padding) {
  if (data == nullptr || data->isEmpty())
    return nullptr;
  sk_sp<AclNinePatchPeeker> peeker(new AclNinePatchPeeker());
  std::unique_ptr<SkCodec> codec = SkCodec::MakeFromStream(
      SkMemoryStream::Make(data), nullptr, peeker.get());
  if (codec == nullptr)
    return nullptr;
  std::unique_ptr<SkAndroidCodec> acodec =
      SkAndroidCodec::MakeFromCodec(std::move(codec));
  if (acodec == nullptr)
    return nullptr;
  const SkImageInfo srcInfo = acodec->getInfo();
  int sampleSize = 1;
  bool justBounds = false, wantMutable = false, wantAlpha8 = false;
  float scale = 1.0f;
  jclass oc = options != nullptr ? env->GetObjectClass(options) : nullptr;
  if (oc != nullptr) {
    if (jfieldID f = env->GetFieldID(oc, "inJustDecodeBounds", "Z"))
      justBounds = env->GetBooleanField(options, f) == JNI_TRUE;
    if (jfieldID f = env->GetFieldID(oc, "inSampleSize", "I")) {
      const int s = env->GetIntField(options, f);
      if (s > 1)
        sampleSize = s;
    }
    if (jfieldID f = env->GetFieldID(oc, "inMutable", "Z"))
      wantMutable = env->GetBooleanField(options, f) == JNI_TRUE;
    if (jfieldID f = env->GetFieldID(oc, "inPreferredConfig",
                                     "Landroid/graphics/Bitmap$Config;")) {
      if (jobject cfg = env->GetObjectField(options, f)) {
        jclass cc = env->GetObjectClass(cfg);
        if (jfieldID nf = env->GetFieldID(cc, "nativeInt", "I"))
          wantAlpha8 = env->GetIntField(cfg, nf) == 1;  // Config.ALPHA_8
        env->DeleteLocalRef(cc);
        env->DeleteLocalRef(cfg);
      }
    }
    // As Android: a resource of one density drawn at another is scaled by
    // their ratio, unless it is already the screen's.
    const auto int_field = [&](const char* name) {
      jfieldID f = env->GetFieldID(oc, name, "I");
      return f != nullptr ? env->GetIntField(options, f) : 0;
    };
    jfieldID scaled = env->GetFieldID(oc, "inScaled", "Z");
    if (scaled != nullptr &&
        env->GetBooleanField(options, scaled) == JNI_TRUE) {
      const int density = int_field("inDensity");
      const int target = int_field("inTargetDensity");
      if (density > 0 && target > 0 && density != int_field("inScreenDensity"))
        scale = static_cast<float>(target) / static_cast<float>(density);
    }
    env->ExceptionClear();
  }
  // out{Width,Height}: the size the sample size gives, before any density
  // scaling, as Android reports it.
  const SkISize dim = acodec->getSampledDimensions(sampleSize);
  if (oc != nullptr) {
    if (jfieldID f = env->GetFieldID(oc, "outWidth", "I"))
      env->SetIntField(options, f, dim.width());
    if (jfieldID f = env->GetFieldID(oc, "outHeight", "I"))
      env->SetIntField(options, f, dim.height());
    env->ExceptionClear();
    env->DeleteLocalRef(oc);
  }
  if (justBounds)
    return nullptr;  // caller only wanted out{Width,Height}
  // A grayscale image asked for as ALPHA_8 decodes to one, its gray levels
  // the alpha, as Android does: apps ship tint masks this way. Any other
  // image ignores the preference and decodes to 32 bits.
  const bool gray =
      wantAlpha8 && acodec->computeOutputColorType(kAlpha_8_SkColorType) ==
                        kGray_8_SkColorType;
  const SkImageInfo sized = srcInfo.makeWH(dim.width(), dim.height());
  const SkImageInfo info = gray ? sized.makeColorType(kGray_8_SkColorType)
                                      .makeAlphaType(kOpaque_SkAlphaType)
                                : sized.makeColorType(kN32_SkColorType)
                                      .makeAlphaType(kPremul_SkAlphaType);
  const SkImageInfo kept = gray ? info.makeColorType(kAlpha_8_SkColorType)
                                      .makeAlphaType(kPremul_SkAlphaType)
                                : info;
  SkBitmap decoded;
  if (!decoded.tryAllocPixels(kept))
    return nullptr;
  SkAndroidCodec::AndroidOptions aopts;
  aopts.fSampleSize = sampleSize;
  const SkCodec::Result r = acodec->getAndroidPixels(
      info, decoded.getPixels(), decoded.rowBytes(), &aopts);
  if (r != SkCodec::kSuccess && r != SkCodec::kIncompleteInput)
    return nullptr;
  auto* w = new AclBitmap();
  const bool willScale = scale != 1.0f;
  if (willScale) {
    const double swd = dim.width() * static_cast<double>(scale) + 0.5;
    const double shd = dim.height() * static_cast<double>(scale) + 0.5;
    if (swd >= INT32_MAX || shd >= INT32_MAX) {  // no such bitmap to be had
      delete w;
      return nullptr;
    }
    const int sw = std::max(1, static_cast<int>(swd));
    const int sh = std::max(1, static_cast<int>(shd));
    if (!w->bitmap.tryAllocPixels(kept.makeWH(sw, sh)) ||
        !decoded.pixmap().scalePixels(
            w->bitmap.pixmap(), SkSamplingOptions(SkFilterMode::kLinear))) {
      delete w;
      return nullptr;
    }
  } else {
    w->bitmap = decoded;
  }
  w->immutable = !wantMutable;  // BitmapFactory results are immutable unless
                                // Options.inMutable
  // The nine-patch data, scaled by the ratio of the sizes as Android does
  // (which can differ slightly from `scale` by the rounding of the size).
  jbyteArray np_chunk = nullptr;
  if (peeker->patch != nullptr) {
    if (willScale)
      peeker->scale(static_cast<float>(w->bitmap.width()) / dim.width(),
                    static_cast<float>(w->bitmap.height()) / dim.height(),
                    w->bitmap.width(), w->bitmap.height());
    np_chunk = env->NewByteArray(static_cast<jsize>(peeker->patch_size));
    if (np_chunk != nullptr)
      env->SetByteArrayRegion(np_chunk, 0,
                              static_cast<jsize>(peeker->patch_size),
                              reinterpret_cast<const jbyte*>(peeker->patch));
  }
  jobject np_insets = peeker->insets(env, scale);
  if (padding != nullptr) {
    const android::Res_png_9patch* p = peeker->patch;
    jclass rc = env->GetObjectClass(padding);
    if (jmethodID set = env->GetMethodID(rc, "set", "(IIII)V"))
      env->CallVoidMethod(padding, set, p != nullptr ? p->paddingLeft : -1,
                          p != nullptr ? p->paddingTop : -1,
                          p != nullptr ? p->paddingRight : -1,
                          p != nullptr ? p->paddingBottom : -1);
    env->DeleteLocalRef(rc);
  }
  return env->NewObject(g_bitmap_class, g_bitmap_ctor,
                        reinterpret_cast<jlong>(w), w->bitmap.width(),
                        w->bitmap.height(), /*density=*/0,
                        /*requestPremultiplied=*/JNI_TRUE, np_chunk, np_insets);
}
// The whole of an InputStream, read through `storage`; null when there is none.
sk_sp<SkData> read_input_stream(JNIEnv* env, jobject is, jbyteArray storage) {
  if (is == nullptr)
    return nullptr;
  jclass isc = env->GetObjectClass(is);
  jmethodID readM = env->GetMethodID(isc, "read", "([BII)I");
  env->DeleteLocalRef(isc);
  if (readM == nullptr) {
    env->ExceptionClear();
    return nullptr;
  }
  jbyteArray buf = storage;
  const bool localBuf = (buf == nullptr);
  if (localBuf)
    buf = env->NewByteArray(16384);
  if (buf == nullptr)
    return nullptr;
  const jsize cap = env->GetArrayLength(buf);
  std::vector<std::uint8_t> all;
  for (;;) {
    const jint nr = env->CallIntMethod(is, readM, buf, 0, cap);
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionClear();
      break;
    }
    if (nr <= 0 || nr > cap)
      break;
    const size_t at = all.size();
    all.resize(at + static_cast<size_t>(nr));
    env->GetByteArrayRegion(buf, 0, nr,
                            reinterpret_cast<jbyte*>(all.data() + at));
  }
  if (localBuf)
    env->DeleteLocalRef(buf);
  if (all.empty())
    return nullptr;
  return SkData::MakeWithCopy(all.data(), all.size());
}
// `length` bytes of a Java array, from `offset`; null when they are not there.
sk_sp<SkData> copy_byte_array(JNIEnv* env,
                              jbyteArray data,
                              jint offset,
                              jint length) {
  if (data == nullptr || offset < 0 || length <= 0 ||
      offset > env->GetArrayLength(data) - length)
    return nullptr;
  sk_sp<SkData> out = SkData::MakeUninitialized(static_cast<size_t>(length));
  env->GetByteArrayRegion(data, offset, length,
                          static_cast<jbyte*>(out->writable_data()));
  return out;
}
// The whole of an android::Asset. a4l uses the real libandroidfw AssetManager
// (register_android_content_AssetManager), so the handle is one.
sk_sp<SkData> copy_asset(jlong nativeAsset) {
  auto* asset = reinterpret_cast<android::Asset*>(nativeAsset);
  if (asset == nullptr)
    return nullptr;
  const off64_t len = asset->getLength();
  if (len <= 0)
    return nullptr;
  const void* buf =
      asset->getBuffer(false /*wordAligned*/);  // whole asset, mmap or heap
  if (buf == nullptr)
    return nullptr;
  return SkData::MakeWithCopy(buf, static_cast<size_t>(len));
}
// nativeDecodeStream(InputStream is, byte[] storage, Rect padding, Options
// opts, long, long).
jobject BitmapFactory_nativeDecodeStream(JNIEnv* env,
                                         jclass,
                                         jobject is,
                                         jbyteArray storage,
                                         jobject padding,
                                         jobject options,
                                         jlong,
                                         jlong) {
  return decode_encoded_to_bitmap(env, read_input_stream(env, is, storage),
                                  options, padding);
}
// nativeDecodeByteArray(byte[] data, int offset, int length, Options opts,
// long, long).
jobject BitmapFactory_nativeDecodeByteArray(JNIEnv* env,
                                            jclass,
                                            jbyteArray data,
                                            jint offset,
                                            jint length,
                                            jobject options,
                                            jlong,
                                            jlong) {
  return decode_encoded_to_bitmap(
      env, copy_byte_array(env, data, offset, length), options, nullptr);
}
// nativeDecodeAsset(long nativeAsset, Rect padding, Options opts, long
// inBitmap, long colorSpace). BitmapFactory.decodeResourceStream / decodeStream
// take the AssetManager fast path for an AssetInputStream, handing us the
// native android::Asset* directly. Telegram's sign-in screens (country flags,
// backgrounds) load images this way; without it every such image threw
// UnsatisfiedLinkError.
jobject BitmapFactory_nativeDecodeAsset(JNIEnv* env,
                                        jclass,
                                        jlong nativeAsset,
                                        jobject padding,
                                        jobject options,
                                        jlong,
                                        jlong) {
  return decode_encoded_to_bitmap(env, copy_asset(nativeAsset), options,
                                  padding);
}

// ── android.graphics.BitmapRegionDecoder (Skia's, over SkAndroidCodec)
// ───────── One part of an encoded image, as a Bitmap: YouTube keeps its seek
// previews as a sheet of small pictures and cuts one out. Java holds a lock
// over each call and checks that the region touches the image. inBitmap is not
// written to, as in BitmapFactory above: the Bitmap returned is a new one.
// Options.inPreferredConfig counts for a grayscale image asked for as ALPHA_8;
// any other comes back in 32 bits.
jobject new_region_decoder(JNIEnv* env, sk_sp<SkData> data) {
  auto brd = data != nullptr && !data->isEmpty()
                 ? android::skia::BitmapRegionDecoder::Make(std::move(data))
                 : nullptr;
  if (brd == nullptr) {
    if (jclass io = env->FindClass("java/io/IOException"))
      env->ThrowNew(io, "Image format not supported");
    return nullptr;
  }
  jclass c = env->FindClass("android/graphics/BitmapRegionDecoder");
  jmethodID ctor =
      c != nullptr ? env->GetMethodID(c, "<init>", "(J)V") : nullptr;
  if (ctor == nullptr)
    return nullptr;  // the exception is the caller's
  jobject o = env->NewObject(c, ctor, reinterpret_cast<jlong>(brd.get()));
  if (o != nullptr)
    brd.release();  // nativeClean's now
  return o;
}
jobject RegionDecoder_fromBytes(JNIEnv* env,
                                jclass,
                                jbyteArray data,
                                jint offset,
                                jint length) {
  return new_region_decoder(env, copy_byte_array(env, data, offset, length));
}
jobject RegionDecoder_fromStream(JNIEnv* env,
                                 jclass,
                                 jobject is,
                                 jbyteArray storage) {
  return new_region_decoder(env, read_input_stream(env, is, storage));
}
jobject RegionDecoder_fromFd(JNIEnv* env, jclass, jobject fd) {
  if (fd == nullptr) {
    if (jclass npe = env->FindClass("java/lang/NullPointerException"))
      env->ThrowNew(npe, "fd");
    return nullptr;
  }
  jclass c = env->GetObjectClass(fd);
  jfieldID f = env->GetFieldID(c, "descriptor", "I");
  env->DeleteLocalRef(c);
  if (f == nullptr)
    return nullptr;  // the exception is the caller's
  return new_region_decoder(env, SkData::MakeFromFD(env->GetIntField(fd, f)));
}
jobject RegionDecoder_fromAsset(JNIEnv* env, jclass, jlong asset) {
  return new_region_decoder(env, copy_asset(asset));
}
jobject RegionDecoder_nativeDecodeRegion(JNIEnv* env,
                                         jclass,
                                         jlong handle,
                                         jint x,
                                         jint y,
                                         jint width,
                                         jint height,
                                         jobject options,
                                         jlong,
                                         jlong) {
  auto* brd = reinterpret_cast<android::skia::BitmapRegionDecoder*>(handle);
  if (brd == nullptr || width <= 0 || height <= 0)
    return nullptr;
  int sampleSize = 1;
  bool wantMutable = false, premultiplied = true, wantAlpha8 = false;
  jclass oc = options != nullptr ? env->GetObjectClass(options) : nullptr;
  if (oc != nullptr) {
    if (jfieldID f = env->GetFieldID(oc, "inSampleSize", "I"))
      sampleSize = std::max(1, env->GetIntField(options, f));
    if (jfieldID f = env->GetFieldID(oc, "inMutable", "Z"))
      wantMutable = env->GetBooleanField(options, f) == JNI_TRUE;
    if (jfieldID f = env->GetFieldID(oc, "inPremultiplied", "Z"))
      premultiplied = env->GetBooleanField(options, f) == JNI_TRUE;
    if (jfieldID f = env->GetFieldID(oc, "inPreferredConfig",
                                     "Landroid/graphics/Bitmap$Config;")) {
      if (jobject cfg = env->GetObjectField(options, f)) {
        jclass cc = env->GetObjectClass(cfg);
        if (jfieldID nf = env->GetFieldID(cc, "nativeInt", "I"))
          wantAlpha8 = env->GetIntField(cfg, nf) == 1;  // Config.ALPHA_8
        env->DeleteLocalRef(cc);
        env->DeleteLocalRef(cfg);
      }
    }
    env->ExceptionClear();
  }
  const bool gray =
      wantAlpha8 &&
      brd->computeOutputColorType(kAlpha_8_SkColorType) == kGray_8_SkColorType;
  const SkColorType ct = gray ? kGray_8_SkColorType : kN32_SkColorType;
  auto w = std::make_unique<AclBitmap>();
  const bool ok = brd->decodeRegion(
      &w->bitmap, nullptr, SkIRect::MakeXYWH(x, y, width, height), sampleSize,
      ct, !premultiplied, brd->computeOutputColorSpace(ct));
  if (oc != nullptr) {  // -1 when it failed, as Android reports it
    if (jfieldID f = env->GetFieldID(oc, "outWidth", "I"))
      env->SetIntField(options, f, ok ? w->bitmap.width() : -1);
    if (jfieldID f = env->GetFieldID(oc, "outHeight", "I"))
      env->SetIntField(options, f, ok ? w->bitmap.height() : -1);
    env->ExceptionClear();
    env->DeleteLocalRef(oc);
  }
  if (!ok)
    return nullptr;
  w->immutable = !wantMutable;
  const int bw = w->bitmap.width(), bh = w->bitmap.height();
  jobject o = env->NewObject(
      g_bitmap_class, g_bitmap_ctor, reinterpret_cast<jlong>(w.get()), bw, bh,
      /*density=*/0, static_cast<jboolean>(premultiplied),
      static_cast<jbyteArray>(nullptr), static_cast<jobject>(nullptr));
  if (o != nullptr)
    w.release();  // the Bitmap's now
  return o;
}
jint RegionDecoder_nativeGetWidth(JNIEnv*, jclass, jlong handle) {
  return reinterpret_cast<android::skia::BitmapRegionDecoder*>(handle)->width();
}
jint RegionDecoder_nativeGetHeight(JNIEnv*, jclass, jlong handle) {
  return reinterpret_cast<android::skia::BitmapRegionDecoder*>(handle)
      ->height();
}
void RegionDecoder_nativeClean(JNIEnv*, jclass, jlong handle) {
  delete reinterpret_cast<android::skia::BitmapRegionDecoder*>(handle);
}

// ── android.graphics.NinePatch (over the npTc chunk)
// ───────────────────────────── The chunk is the (deserialized) Res_png_9patch
// a nine-patch Bitmap carries. validate copies it to the native heap and hands
// back the pointer NinePatch/NinePatchDrawable holds.
jboolean NinePatch_isNinePatchChunk(JNIEnv* env, jclass, jbyteArray obj) {
  if (obj == nullptr || env->GetArrayLength(obj) <
                            static_cast<jsize>(sizeof(android::Res_png_9patch)))
    return JNI_FALSE;
  jbyte* arr = env->GetByteArrayElements(obj, nullptr);
  if (arr == nullptr)
    return JNI_FALSE;
  const auto* chunk = reinterpret_cast<const android::Res_png_9patch*>(arr);
  const int8_t was = chunk->wasDeserialized;
  env->ReleaseByteArrayElements(obj, arr, JNI_ABORT);
  return was != -1 ? JNI_TRUE : JNI_FALSE;  // deserialized ⇒ a valid chunk
}
// validate: the copy is deserialized, as Android's is. Res_png_9patch::
// deserialize works out where the divisions and colors are from the counts. A
// chunk an app builds itself has those offsets 0 (WhatsApp's chat bubbles);
// taken as written, the divisions came from the chunk's own header and the
// bitmap was drawn stretched whole. A chunk shorter than its counts say is
// zero-filled to that length, so nothing reads past the copy.
jlong NinePatch_validateNinePatchChunk(JNIEnv* env, jclass, jbyteArray obj) {
  const jsize sz = obj != nullptr ? env->GetArrayLength(obj) : 0;
  if (sz < static_cast<jsize>(sizeof(android::Res_png_9patch))) {
    if (jclass re = env->FindClass("java/lang/RuntimeException"))
      env->ThrowNew(re, "Array too small for chunk.");
    return 0;
  }
  android::Res_png_9patch head;
  env->GetByteArrayRegion(obj, 0, sizeof(head),
                          reinterpret_cast<jbyte*>(&head));
  const auto count = [](int8_t n) {
    return static_cast<size_t>(std::max(0, int{n}));
  };
  const size_t counted =
      sizeof(head) +
      sizeof(int32_t) *
          (count(head.numXDivs) + count(head.numYDivs) + count(head.numColors));
  auto* storage = new int8_t[std::max(static_cast<size_t>(sz), counted)]();
  env->GetByteArrayRegion(obj, 0, sz, reinterpret_cast<jbyte*>(storage));
  return reinterpret_cast<jlong>(android::Res_png_9patch::deserialize(storage));
}
void NinePatch_nativeFinalize(JNIEnv*, jclass, jlong chunk) {
  delete[] reinterpret_cast<int8_t*>(chunk);
}

// Canvas.nDrawNinePatch: draw the nine-patch bitmap into `dst` with Skia's
// lattice (the chunk's stretch divs). Fixed-color/transparent regions aren't
// mapped: their pixels are drawn instead, which look the same.
void Canvas_nDrawNinePatch(JNIEnv*,
                           jclass,
                           jlong canvas,
                           jlong bitmapHandle,
                           jlong chunkHandle,
                           jfloat left,
                           jfloat top,
                           jfloat right,
                           jfloat bottom,
                           jlong paintHandle,
                           jint screenDensity,
                           jint bitmapDensity) {
  tick_draw();
  auto* c = canvas_sk(canvas);
  auto* b = reinterpret_cast<AclBitmap*>(bitmapHandle);
  const auto* chunk =
      reinterpret_cast<const android::Res_png_9patch*>(chunkHandle);
  if (c == nullptr || b == nullptr || chunk == nullptr)
    return;
  const int w = b->bitmap.width(), h = b->bitmap.height();
  // NinePatchUtils::SetLatticeDivs (AOSP, Apache-2.0), inlined: the last div ==
  // size carries no extra info and Skia rejects it.
  SkCanvas::Lattice lattice{};
  lattice.fXCount = std::max(0, int{chunk->numXDivs});
  lattice.fYCount = std::max(0, int{chunk->numYDivs});
  lattice.fXDivs = chunk->getXDivs();
  lattice.fYDivs = chunk->getYDivs();
  if (lattice.fXCount > 0 && w == lattice.fXDivs[lattice.fXCount - 1])
    lattice.fXCount--;
  if (lattice.fYCount > 0 && h == lattice.fYDivs[lattice.fYCount - 1])
    lattice.fYCount--;
  lattice.fRectTypes = nullptr;
  lattice.fColors = nullptr;
  lattice.fBounds = nullptr;
  auto* ap = reinterpret_cast<AclPaint*>(paintHandle);
  sk_sp<SkImage> img = image_of(*b);
  if (img == nullptr)
    return;
  // A nine-patch of another density than the canvas's is drawn scaled by
  // their ratio about its top left corner, as Android does. A canvas with no
  // density (a view's) takes it as it is.
  const bool scaled = screenDensity != bitmapDensity && screenDensity != 0 &&
                      bitmapDensity != 0;
  SkRect dst = SkRect::MakeLTRB(left, top, right, bottom);
  SkAutoCanvasRestore keep(c, scaled);
  if (scaled) {
    const float s = static_cast<float>(screenDensity) / bitmapDensity;
    c->translate(left, top);
    c->scale(s, s);
    dst = SkRect::MakeWH((right - left) / s, (bottom - top) / s);
  }
  // Filtered whatever the paint says, as hwui draws nine-patches: a patch
  // stretched unfiltered shows hard steps.
  c->drawImageLattice(img.get(), lattice, dst, SkFilterMode::kLinear,
                      ap != nullptr ? &ap->paint : nullptr);
}

// android.graphics.drawable.AnimatedVectorDrawable: a4l re-owns the render
// stack (ADR-4, hwui dropped), and the RenderThread AnimatorSet backing this
// lives in hwui. Stub the animator seam so an AVD inflates and draws its
// underlying (static) VectorDrawable — the animation itself is a follow-on.
// Property-holder creators return a non-zero sentinel; control calls are
// no-ops. The AnimatorSet ptr is wrapped in a VirtualRefBasePtr
// (inc/decStrong'd), so it must be a real ref-counted object, not a sentinel.
// Property holders may be too — hand out real ones as well.
const JNINativeMethod kAnimatedVectorDrawable[] = {
    {"nCreateAnimatorSet", "()J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass) -> jlong {
       return reinterpret_cast<jlong>(new VirtualLightRefBase());
     })},
    {"nSetVectorDrawableTarget", "(JJ)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jlong) {})},
    {"nAddAnimator", "(JJJJJII)V",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jlong, jlong, jlong, jlong, jint, jint) {
         })},
    {"nSetPropertyHolderData", "(J[FI)V",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jfloatArray, jint) {})},
    {"nSetPropertyHolderData", "(J[II)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jintArray, jint) {})},
    {"nStart",
     "(JLandroid/graphics/drawable/"
     "AnimatedVectorDrawable$VectorDrawableAnimatorRT;I)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jobject, jint) {})},
    {"nReverse",
     "(JLandroid/graphics/drawable/"
     "AnimatedVectorDrawable$VectorDrawableAnimatorRT;I)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jobject, jint) {})},
    {"nCreateGroupPropertyHolder", "(JIFF)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jint, jfloat, jfloat) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nCreatePathDataPropertyHolder", "(JJJ)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jlong, jlong) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nCreatePathColorPropertyHolder", "(JIII)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jint, jint, jint) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nCreatePathPropertyHolder", "(JIFF)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jint, jfloat, jfloat) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nCreateRootAlphaPropertyHolder", "(JFF)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jfloat, jfloat) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nEnd", "(J)V", reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) {})},
    {"nReset", "(J)V", reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) {})},
};

// android.graphics.animation.NativeInterpolatorFactory: each returns a native
// Interpolator handle used by the RenderThread AVD animator
// (VectorDrawableAnimatorRT). That animator is hwui-only and a4l stubs its
// whole native chain to no-ops (kAnimatedVectorDrawable above), so the handle
// is handed to nAddAnimator and never dereferenced — it only has to be
// non-zero. Without these an AVD with a path/animated interpolator
// (btn_radio_material_anim → RadioButton/Switch) throws UnsatisfiedLinkError at
// inflation. One shared non-null address, so no per-call allocation or leak
// (and it is a plain byte, never a VirtualRefBase, so a stray inc/decStrong
// can't delete it).
jlong stub_interpolator() {
  static const char sink = 0;
  return reinterpret_cast<jlong>(&sink);
}
const JNINativeMethod kNativeInterpolatorFactory[] = {
    {"createAccelerateDecelerateInterpolator", "()J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass) -> jlong { return stub_interpolator(); })},
    {"createAccelerateInterpolator", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return stub_interpolator();
     })},
    {"createAnticipateInterpolator", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return stub_interpolator();
     })},
    {"createAnticipateOvershootInterpolator", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return stub_interpolator();
     })},
    {"createBounceInterpolator", "()J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass) -> jlong { return stub_interpolator(); })},
    {"createCycleInterpolator", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return stub_interpolator();
     })},
    {"createDecelerateInterpolator", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return stub_interpolator();
     })},
    {"createLinearInterpolator", "()J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass) -> jlong { return stub_interpolator(); })},
    {"createOvershootInterpolator", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return stub_interpolator();
     })},
    {"createPathInterpolator", "([F[F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloatArray, jfloatArray)
                                 -> jlong { return stub_interpolator(); })},
    {"createLutInterpolator", "([F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloatArray) -> jlong {
       return stub_interpolator();
     })},
};

const JNINativeMethod kColorFilter[] = {
    {"nativeGetFinalizer", "()J",
     reinterpret_cast<void*>(ColorFilter_nativeGetFinalizer)},
};
const JNINativeMethod kBlendModeColorFilter[] = {
    {"native_CreateBlendModeFilter", "(II)J",
     reinterpret_cast<void*>(BlendModeColorFilter_native_Create)},
};
const JNINativeMethod kLightingColorFilter[] = {
    {"native_CreateLightingFilter", "(II)J",
     reinterpret_cast<void*>(LightingColorFilter_native_Create)},
};
const JNINativeMethod kColorMatrixColorFilter[] = {
    {"nativeColorMatrixFilter", "([F)J",
     reinterpret_cast<void*>(ColorMatrixColorFilter_nativeCreate)},
};

const JNINativeMethod kNinePatch[] = {
    {"isNinePatchChunk", "([B)Z",
     reinterpret_cast<void*>(NinePatch_isNinePatchChunk)},
    {"validateNinePatchChunk", "([B)J",
     reinterpret_cast<void*>(NinePatch_validateNinePatchChunk)},
    {"nativeFinalize", "(J)V",
     reinterpret_cast<void*>(NinePatch_nativeFinalize)},
};

const JNINativeMethod kImageDecoder[] = {
    {"nCreate",
     "(JZLandroid/graphics/ImageDecoder$Source;)Landroid/graphics/"
     "ImageDecoder;",
     reinterpret_cast<void*>(ImageDecoder_nCreateAsset)},
    {"nCreate",
     "([BIIZLandroid/graphics/ImageDecoder$Source;)Landroid/graphics/"
     "ImageDecoder;",
     reinterpret_cast<void*>(ImageDecoder_nCreateBytes)},
    {"nCreate",
     "(Ljava/io/InputStream;[BZLandroid/graphics/ImageDecoder$Source;)Landroid/"
     "graphics/ImageDecoder;",
     reinterpret_cast<void*>(ImageDecoder_nCreateStream)},
    {"nCreate",
     "(Ljava/nio/ByteBuffer;IIZLandroid/graphics/ImageDecoder$Source;)Landroid/"
     "graphics/ImageDecoder;",
     reinterpret_cast<void*>(ImageDecoder_nCreateBuffer)},
    {"nCreate",
     "(Ljava/io/FileDescriptor;JZLandroid/graphics/ImageDecoder$Source;)"
     "Landroid/graphics/ImageDecoder;",
     reinterpret_cast<void*>(ImageDecoder_nCreateFd)},
    {"nDecodeBitmap",
     "(JLandroid/graphics/ImageDecoder;ZIILandroid/graphics/"
     "Rect;ZIZZZJZ)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(ImageDecoder_nDecodeBitmap)},
    {"nGetSampledSize", "(JI)Landroid/util/Size;",
     reinterpret_cast<void*>(ImageDecoder_nGetSampledSize)},
    {"nGetPadding", "(JLandroid/graphics/Rect;)V",
     reinterpret_cast<void*>(ImageDecoder_nGetPadding)},
    {"nClose", "(J)V", reinterpret_cast<void*>(ImageDecoder_nClose)},
};
const JNINativeMethod kBitmapRegionDecoder[] = {
    {"nativeNewInstance", "([BII)Landroid/graphics/BitmapRegionDecoder;",
     reinterpret_cast<void*>(RegionDecoder_fromBytes)},
    {"nativeNewInstance",
     "(Ljava/io/InputStream;[B)Landroid/graphics/BitmapRegionDecoder;",
     reinterpret_cast<void*>(RegionDecoder_fromStream)},
    {"nativeNewInstance",
     "(Ljava/io/FileDescriptor;)Landroid/graphics/BitmapRegionDecoder;",
     reinterpret_cast<void*>(RegionDecoder_fromFd)},
    {"nativeNewInstance", "(J)Landroid/graphics/BitmapRegionDecoder;",
     reinterpret_cast<void*>(RegionDecoder_fromAsset)},
    {"nativeDecodeRegion",
     "(JIIIILandroid/graphics/BitmapFactory$Options;JJ)"
     "Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(RegionDecoder_nativeDecodeRegion)},
    {"nativeGetWidth", "(J)I",
     reinterpret_cast<void*>(RegionDecoder_nativeGetWidth)},
    {"nativeGetHeight", "(J)I",
     reinterpret_cast<void*>(RegionDecoder_nativeGetHeight)},
    {"nativeClean", "(J)V", reinterpret_cast<void*>(RegionDecoder_nativeClean)},
};

const JNINativeMethod kBitmapFactory[] = {
    {"nativeDecodeStream",
     "(Ljava/io/InputStream;[BLandroid/graphics/Rect;Landroid/graphics/"
     "BitmapFactory$Options;JJ)"
     "Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(BitmapFactory_nativeDecodeStream)},
    {"nativeDecodeByteArray",
     "([BIILandroid/graphics/BitmapFactory$Options;JJ)Landroid/graphics/"
     "Bitmap;",
     reinterpret_cast<void*>(BitmapFactory_nativeDecodeByteArray)},
    {"nativeDecodeAsset",
     "(JLandroid/graphics/Rect;Landroid/graphics/"
     "BitmapFactory$Options;JJ)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(BitmapFactory_nativeDecodeAsset)},
};

const JNINativeMethod kBitmap[] = {
    {"nativeCreate", "([IIIIIIZJ)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(Bitmap_nativeCreate)},
    {"nativeGetNativeFinalizer", "()J",
     reinterpret_cast<void*>(Bitmap_nativeGetNativeFinalizer)},
    {"nativeGetPixel", "(JII)I",
     reinterpret_cast<void*>(Bitmap_nativeGetPixel)},
    {"nativeGetPixels", "(J[IIIIIII)V",
     reinterpret_cast<void*>(Bitmap_nativeGetPixels)},
    {"nativeSetPixel", "(JIII)V",
     reinterpret_cast<void*>(Bitmap_nativeSetPixel)},
    {"nativeSetPixels", "(J[IIIIIII)V",
     reinterpret_cast<void*>(Bitmap_nativeSetPixels)},
    {"nativeCopyPixelsToBuffer", "(JLjava/nio/Buffer;)V",
     reinterpret_cast<void*>(Bitmap_nativeCopyPixelsToBuffer)},
    {"nativeCopyPixelsFromBuffer", "(JLjava/nio/Buffer;)V",
     reinterpret_cast<void*>(Bitmap_nativeCopyPixelsFromBuffer)},
    {"nativeGetAllocationByteCount", "(J)I",
     reinterpret_cast<void*>(Bitmap_nativeGetAllocationByteCount)},
    {"nativeSetHasAlpha", "(JZZ)V",
     reinterpret_cast<void*>(Bitmap_nativeSetHasAlpha)},
    {"nativeErase", "(JI)V", reinterpret_cast<void*>(Bitmap_nativeErase)},
    {"nativeCopy", "(JIZ)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(Bitmap_nativeCopy)},
    {"nativeExtractAlpha", "(JJ[I)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(Bitmap_nativeExtractAlpha)},
    {"nativeWriteToParcel", "(JILandroid/os/Parcel;)Z",
     reinterpret_cast<void*>(Bitmap_nativeWriteToParcel)},
    {"nativeCreateFromParcel", "(Landroid/os/Parcel;)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(Bitmap_nativeCreateFromParcel)},
    {"nativeCopyAshmem", "(J)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(Bitmap_nativeCopyAshmem)},
    {"nativeCopyAshmemConfig", "(JI)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(Bitmap_nativeCopyAshmemConfig)},
    {"nativeComputeColorSpace", "(J)Landroid/graphics/ColorSpace;",
     reinterpret_cast<void*>(Bitmap_nativeComputeColorSpace)},
    {"nativeCompress", "(JIILjava/io/OutputStream;[B)Z",
     reinterpret_cast<void*>(Bitmap_nativeCompress)},
    {"nativeIsPremultiplied", "(J)Z",
     reinterpret_cast<void*>(Bitmap_nativeIsPremultiplied)},
    {"nativeHasAlpha", "(J)Z", reinterpret_cast<void*>(Bitmap_nativeHasAlpha)},
    {"nativeHasMipMap", "(J)Z",
     reinterpret_cast<void*>(Bitmap_nativeHasMipMap)},
    {"nativeConfig", "(J)I", reinterpret_cast<void*>(Bitmap_nativeConfig)},
    {"nativeIsImmutable", "(J)Z",
     reinterpret_cast<void*>(Bitmap_nativeIsImmutable)},
    {"nativeIsBackedByAshmem", "(J)Z",
     reinterpret_cast<void*>(Bitmap_nativeIsBackedByAshmem)},
    {"nativePrepareToDraw", "(J)V",
     reinterpret_cast<void*>(Bitmap_nativePrepareToDraw)},
    {"nativeGenerationId", "(J)I",
     reinterpret_cast<void*>(Bitmap_nativeGenerationId)},
    {"nativeRowBytes", "(J)I", reinterpret_cast<void*>(Bitmap_nativeRowBytes)},
    {"nativeSetImmutable", "(J)V",
     reinterpret_cast<void*>(Bitmap_nativeSetImmutable)},
    {"nativeSetHasMipMap", "(JZ)V",
     reinterpret_cast<void*>(Bitmap_nativeSetHasMipMap)},
    {"nativeSetPremultiplied", "(JZ)V",
     reinterpret_cast<void*>(Bitmap_nativeSetPremultiplied)},
    {"nativeSetColorSpace", "(JJ)V",
     reinterpret_cast<void*>(Bitmap_nativeSetColorSpace)},
    {"nativeRecycle", "(J)V", reinterpret_cast<void*>(Bitmap_nativeRecycle)},
    {"nativeReconfigure", "(JIIIZ)V",
     reinterpret_cast<void*>(Bitmap_nativeReconfigure)},
};
// ── RenderNode record/replay (Compose)
// ─────────────────────────────────────────────────────── Compose records each
// layer's content into a RenderNode via RecordingCanvas (beginRecording -> draw
// ops -> endRecording), then paints it with canvas.drawRenderNode(node). a4l
// re-owns this on Skia: a RenderNode's recording canvas is an SkPictureRecorder
// (its SkCanvas ptr is STABLE across begin/reset on the same recorder, so the
// pool's nResetDisplayListCanvas works); endRecording finalizes the SkPicture
// into the node; drawRenderNode replays it with the node's transform/alpha/
// clip. a4l's top-level (present-root) node is special: its RecordingCanvas
// draws IMMEDIATELY onto the GPU SkCanvas (set via
// acl_graphics_set_present_canvas) so the whole tree renders GPU-native.
jlong g_present_gpu_canvas = 0;
std::mutex g_rec_mu;
std::unordered_map<SkCanvas*, SkPictureRecorder*>
    g_recorders;  // recording canvas -> its recorder
// DIAG counters (Compose record/replay): begins=non-root nCreate, finishes,
// replays=nDrawRenderNode.
std::atomic<std::uint64_t> g_rn_begins{0}, g_rn_finishes{0}, g_rn_replays{0};
extern "C" std::uint64_t acl_graphics_profile_recstats() {
  return (g_rn_begins.load() << 40) | (g_rn_finishes.load() << 20) |
         g_rn_replays.load();
}

extern "C" void acl_graphics_set_present_canvas(jlong c) {
  g_present_gpu_canvas = c;
}

// ── NodeRecorder: segmented display-list recording (hwui live-reference model)
// ──────────────── A RenderNode's recording canvas. It records the node's own
// draw ops into an SkPictureRecorder, and at each child/texture-layer boundary
// (nDrawRenderNode / nDrawTextureLayer) it FINISHES the current segment into a
// Picture DisplayItem, records a live Child/Layer boundary, and BEGINS a fresh
// segment — so children are references the native walk resolves live, never
// snapshots. The Java-held handle (a kRecorderTag-tagged NodeRecorder*) is
// stable across splits; canvas_sk() resolves it to `seg`, the current segment's
// canvas, which changes each split. One NodeRecorder is pooled/reused across
// many nodes (nReset per node, nFinish moves its items into that node's
// display_list). The pre-split CTM is re-applied to each new segment (carry_m)
// so own-content after a boundary keeps its transform; SkPicture playback
// composes the recorded setMatrix with the walk CTM, so this nests correctly.
struct NodeRecorder {
  SkPictureRecorder rec;
  SkCanvas* seg = nullptr;  // current segment's recording canvas (null between
                            // finish and reset)
  int w = 1, h = 1;
  SkMatrix carry_m = SkMatrix::I();  // CTM at the last boundary, re-applied to
                                     // the next segment
  // The clip at the last boundary (bounds, node space), re-applied to the next
  // segment so the node's own ops after a child stay clipped too.
  bool carry_has_clip = false;
  SkRect carry_clip = SkRect::MakeEmpty();
  int carry_saves = 0;  // unbalanced save() depth carried across the boundary
  // CTM captured at each outstanding save() (the value its restore returns to),
  // mirroring the seg's save stack above the base. A single carry_m can only
  // restore the TOP CTM after a split — these per-level baselines let begin_seg
  // re-save each level at its ORIGINAL restore-CTM, so a translate that
  // straddles a child boundary is undone by the post-boundary restore instead
  // of leaking into the next sibling (the setup-button rightward drift).
  std::vector<SkMatrix> save_ctms;
  bool z_enabled = false;  // inside a RecordingCanvas.enableZ() region
                           // (children are Z-sorted)
  std::vector<DisplayItem> items;

  explicit NodeRecorder(int W, int H) { reset(W, H); }

  // Begin a segment, restoring the canvas STATE the recording was in when the
  // previous segment was split: the CTM (carry_m) and the save-stack DEPTH
  // (carry_saves). The depth matters because the framework saves the canvas
  // before dispatchDraw and restores after (fading edges / clipChildren),
  // straddling child boundaries — without re-issuing the saves, the restore in
  // the next segment underflows ("more restores than saves"). Balanced saves
  // are auto-closed at finishRecording.
  void begin_seg() {
    seg = rec.beginRecording(SkRect::MakeIWH(w, h));
    if (seg == nullptr)
      return;
    // Rebuild the save stack, giving each level its ORIGINAL restore-CTM
    // (save_ctms) rather than the post-boundary carry_m — otherwise a translate
    // issued after a save but before the boundary is baked into every re-saved
    // level's baseline and leaks into later siblings. The COUNT is driven by
    // carry_saves (authoritative from getSaveCount); any level we didn't track
    // falls back to carry_m (the old behavior), so the save depth stays
    // balanced regardless. Playback composes each recorded setMatrix with the
    // walk CTM, so these compose correctly under the live walk.
    const int tracked = static_cast<int>(save_ctms.size());
    for (int i = 0; i < carry_saves; ++i) {
      const SkMatrix& base = (i < tracked) ? save_ctms[i] : carry_m;
      seg->setMatrix(base);
      seg->save();
    }
    // The clip goes in the innermost save level, where a clip issued just
    // before a child (save, clipRect, drawChild, restore) lives; the restore
    // that straddles the boundary then drops it, as in an unsplit recording.
    if (carry_has_clip) {
      seg->resetMatrix();
      seg->clipRect(carry_clip);
    }
    if (carry_saves > 0 || carry_has_clip || !carry_m.isIdentity())
      seg->setMatrix(carry_m);
  }
  // Finalize the current segment into a Picture item (dropped if it recorded
  // nothing).
  void flush_seg() {
    if (seg == nullptr)
      return;
    sk_sp<SkPicture> pic = rec.finishRecordingAsPicture();
    seg = nullptr;
    if (pic && pic->approximateOpCount(true) > 0) {
      DisplayItem it;
      it.kind = DisplayItem::Kind::Picture;
      it.picture = std::move(pic);
      items.push_back(std::move(it));
    }
  }
  // Split at a boundary: capture the node-local CTM + save depth, finish the
  // segment, push the boundary, restart the recording in the same canvas state
  // so post-boundary ops (and the framework's straddling restore) behave as if
  // the recording were never split.
  void split(DisplayItem&& boundary) {
    const int sc =
        seg != nullptr ? seg->getSaveCount() : 1;  // 1 == base (no extra saves)
    carry_m = seg != nullptr ? seg->getTotalMatrix() : SkMatrix::I();
    carry_saves = sc > 1 ? sc - 1 : 0;
    boundary.matrix = carry_m;
    // A recording starts clipped to its cull rect (w x h); anything tighter
    // was asked for by the View.
    carry_has_clip = false;
    if (seg != nullptr) {
      const SkIRect full = SkIRect::MakeWH(w, h);
      const SkIRect dc = seg->isClipEmpty() ? SkIRect::MakeEmpty()
                                            : seg->getDeviceClipBounds();
      if (dc.isEmpty() || !dc.contains(full)) {
        carry_has_clip = true;
        carry_clip = SkRect::Make(dc);
      }
    }
    boundary.has_clip = carry_has_clip;
    boundary.clip = carry_clip;
    flush_seg();
    items.push_back(std::move(boundary));
    begin_seg();
  }
  void boundary_child(AclRenderNode* child) {
    DisplayItem it;
    it.kind = DisplayItem::Kind::Child;
    // Under force_record (the overlay pass), the child is re-recorded every
    // present, so a live reference would race the RenderThread's deferred walk
    // (see freeze_subtree). Snapshot it immutably instead. Cached main content
    // (force_record off) stays a cheap live reference — the hwui model. Opt out
    // with ACL_NO_OVERLAY_FREEZE.
    static const bool no_freeze = [] {
      const char* v = std::getenv("ACL_NO_OVERLAY_FREEZE");
      return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (!no_freeze && child != nullptr &&
        g_force_record.load(std::memory_order_relaxed) &&
        !child->is_present_root) {
      it.child = freeze_subtree(child);
      it.frozen = true;
    } else {
      it.child = sk_ref_sp(child);
    }
    it.z_ordered = z_enabled;
    split(std::move(it));
  }
  void boundary_layer(AclTextureLayer* layer) {
    DisplayItem it;
    it.kind = DisplayItem::Kind::Layer;
    it.layer = layer;
    split(std::move(it));
  }
  // A WebView Vulkan functor, recorded as an in-order boundary (NOT baked into
  // a segment picture, whose no-op onDraw would drop it) so the walk draws it
  // at its z-position on the GPU canvas — native views above the WebView then
  // composite on top instead of the functor painting over them.
  void boundary_functor(int functor) {
    DisplayItem it;
    it.kind = DisplayItem::Kind::Functor;
    it.functor = functor;
    split(std::move(it));
  }
  // A hole the current segment punches, in the node's space. Not a boundary:
  // the clear is in the segment's picture, and this only says where it is.
  void note_hole(SkPath hole) {
    DisplayItem it;
    it.kind = DisplayItem::Kind::Hole;
    it.hole = std::move(hole);
    items.push_back(std::move(it));
  }
  void reset(int W, int H) {
    if (seg != nullptr) {
      rec.finishRecordingAsPicture();
      seg = nullptr;
    }
    items.clear();
    carry_m = SkMatrix::I();
    carry_saves = 0;
    carry_has_clip = false;
    save_ctms.clear();
    z_enabled = false;
    w = W > 0 ? W : 1;
    h = H > 0 ? H : 1;
    begin_seg();
  }
  std::vector<DisplayItem> finish() {
    flush_seg();
    return std::move(items);
  }
};

inline NodeRecorder* recorder_of(jlong h) {
  return reinterpret_cast<NodeRecorder*>(h & ~kRecorderTag);
}
SkCanvas* recorder_seg_canvas(jlong h) {
  auto* nr = recorder_of(h);
  return nr != nullptr ? nr->seg : nullptr;
}
void free_node_recorder(jlong h) {
  delete recorder_of(h);
}

// Keep a recorder's per-save-level CTM stack in step with the app's
// save/restore calls (see NodeRecorder::save_ctms / begin_seg). No-ops for
// non-recorder (present / raster) canvas handles.
void recorder_note_save(jlong h) {
  if (!is_recorder_handle(h))
    return;
  if (auto* nr = recorder_of(h))
    if (nr->seg != nullptr)
      nr->save_ctms.push_back(nr->seg->getTotalMatrix());
}
void recorder_note_restore(jlong h) {
  if (!is_recorder_handle(h))
    return;
  if (auto* nr = recorder_of(h))
    if (!nr->save_ctms.empty())
      nr->save_ctms.pop_back();
}
void recorder_note_restore_to(jlong h, int count) {
  if (!is_recorder_handle(h))
    return;
  if (auto* nr = recorder_of(h)) {
    const int target =
        count > 1 ? count - 1 : 0;  // outstanding saves above the base level
    while (static_cast<int>(nr->save_ctms.size()) > target)
      nr->save_ctms.pop_back();
  }
}

// ── Deferred present (Step 1 of the UI-thread/RenderThread split)
// ───────────────────────────── Normally the present-root RecordingCanvas draws
// IMMEDIATELY onto the GPU SkCanvas, so View.draw does GrContext work on the
// present thread — which cannot be moved off it (GrDirectContext is
// single-threaded). When deferral is on, the present-root instead records into
// an SkPicture on the UI thread (no GrContext), and the picture is REPLAYED
// onto the GPU canvas at gpu_end (eventually on a dedicated RenderThread). This
// is the enabler for the WebView producer/consumer thread split; see
// webview-renderthread-fix. Env-gated (ACL_PRESENT_RT) so the immediate path
// stays the default.
std::atomic<int> g_present_defer{0};
SkPictureRecorder* g_present_recorder =
    nullptr;  // owns the present-root recording canvas (UI thread)
SkCanvas* g_present_record_canvas =
    nullptr;  // stable across begin/finish/begin
// ACL_PRESENT_WALK: record the present-root into a NodeRecorder (like every
// other node) and, at replay, WALK it directly on the GPU canvas instead of
// drawPicture(flat present picture). This lets WebView functors draw at their
// z-position on the DIRECT present canvas (native overlays above the WebView
// then compose on top), which the drawPicture path cannot do — a Vulkan
// AwDrawFn secondary-command-buffer draw only works on the direct canvas, not
// replayed from inside a picture. The present-root's display list is
// snapshotted (vector copy) at take_for_render for the same top-level
// thread-safety the immutable picture gave; child nodes stay live-resolved at
// the walk (unchanged). Opt-in until verified.
bool present_walk() {
  // DEFAULT ON (in deferred present): walk the present-root directly so WebView
  // functors z-order correctly (map renders + native overlays on top). Opt out
  // with ACL_PRESENT_NOWALK to revert to the legacy flat-picture drawPicture
  // replay (functors drawn last — overlays covered). ACL_PRESENT_WALK is still
  // honored to force it on. Verified crash-free + render-parity across the
  // F-Droid corpus.
  static const bool on = std::getenv("ACL_PRESENT_NOWALK") == nullptr;
  return on;
}
AclRenderNode* g_present_root_node =
    nullptr;                   // the present-root node (walk mode)
jlong g_present_root_rec = 0;  // its NodeRecorder handle (walk mode)
int g_present_walk_w = 1,
    g_present_walk_h = 1;  // present size, for the replay temp-root bounds
std::vector<DisplayItem>
    g_present_dl_ready;  // display list recorded this tick (UI thread)
std::vector<DisplayItem>
    g_present_dl_rendering;  // snapshot handed to the RenderThread
void draw_rendernode_immediate(
    SkCanvas* c,
    AclRenderNode* n);  // defined below; used by replay (walk)
// Double-buffered picture handoff for the one-frame-behind RenderThread: the UI
// thread records into `ready`; at post time (still UI thread) it snapshots
// ready->rendering; the RenderThread replays `rendering`. Pictures from
// finishRecordingAsPicture are immutable, so the RT only reads immutable data;
// the sk_sp swaps are guarded by g_present_pic_mu. (Single-thread Step 1/2 use
// the same path; take is called right before replay there.)
sk_sp<SkPicture> g_present_picture_ready;
sk_sp<SkPicture>
    g_present_picture_held;  // one-frame-lag: the frame recorded LAST tick
sk_sp<SkPicture> g_present_picture_rendering;
// WebView functors can't be recorded into the picture: an SkDrawable is
// snapshotted via its onDraw (a no-op for AclVkFunctorDrawable — only
// onSnapGpuDrawHandler does GPU work), so the GPU secondary-CB path is lost.
// Instead capture each functor's transform+clip at record time and draw it
// DIRECTLY onto the GPU canvas at replay (where the snap handler fires). Same
// ready/rendering double-buffer as the picture.
struct PresentFunctor {
  int functor;
  SkMatrix matrix;
  SkIRect clip;
};
std::vector<PresentFunctor> g_present_functors_ready;
std::vector<PresentFunctor> g_present_functors_held;
std::vector<PresentFunctor> g_present_functors_rendering;
std::mutex g_present_pic_mu;
extern "C" bool acl_graphics_draw_webview_functor(void* sk_canvas, int functor);
extern "C" void acl_graphics_set_present_defer(int on) {
  g_present_defer.store(on, std::memory_order_relaxed);
}
// Whether the frame is recorded first and drawn when it ends (gpu_dmabuf.cpp).
extern "C" bool acl_graphics_present_deferred() {
  return g_present_defer.load(std::memory_order_relaxed) != 0;
}
// Called each frame before View.draw (UI thread): (re)begin recording. No-op
// unless deferring. ACL_PRESENT_DEFER_DEBUG=1 traces the deferred handoff
// (record -> take -> replay). The failure it exists for is a white window with
// content clearly being drawn, where the question is which stage drops it:
// nothing recorded, recorded but not handed over, or handed over but not
// replayed.
bool present_defer_debug() {
  static const bool on = [] {
    const char* v = std::getenv("ACL_PRESENT_DEFER_DEBUG");
    return v != nullptr && *v != '\0' && *v != '0';
  }();
  return on;
}
extern "C" void acl_graphics_present_begin_record(int w, int h) {
  if (!g_present_defer.load(std::memory_order_relaxed))
    return;
  if (present_walk()) {
    g_present_walk_w = w > 0 ? w : 1;
    g_present_walk_h = h > 0 ? h : 1;
    if (g_present_root_rec != 0)
      recorder_of(g_present_root_rec)->reset(w, h);
    std::lock_guard<std::mutex> lk(g_present_pic_mu);
    g_present_functors_ready.clear();
    return;
  }
  if (g_present_recorder == nullptr)
    return;
  SkCanvas* c = g_present_recorder->beginRecording(
      SkRect::MakeIWH(w > 0 ? w : 1, h > 0 ? h : 1));
  // The cached canvas pointer is handed to Java once (nCreate) and reused every
  // frame. If beginRecording ever returns a DIFFERENT canvas, Java records into
  // a canvas nobody finishes and the window goes white -- so assert the
  // assumption rather than trusting it.
  if (c != g_present_record_canvas && present_defer_debug())
    std::fprintf(stderr,
                 "[acl.present] begin_record: canvas moved %p -> %p (Java "
                 "holds the old one)\n",
                 static_cast<void*>(g_present_record_canvas),
                 static_cast<void*>(c));
  std::lock_guard<std::mutex> lk(g_present_pic_mu);
  g_present_functors_ready.clear();
}
// Capture a WebView functor's placement during View.draw (UI thread), so replay
// can draw it directly onto the GPU canvas. `sk_canvas` is the present recorder
// canvas at the WebView's position.
extern "C" void acl_graphics_present_record_functor(void* sk_canvas,
                                                    int functor) {
  auto* c = reinterpret_cast<SkCanvas*>(sk_canvas);
  if (c == nullptr)
    return;
  SkIRect clip = c->getDeviceClipBounds();
  if (clip.isEmpty())
    clip = SkIRect::MakeWH(c->imageInfo().width(), c->imageInfo().height());
  std::lock_guard<std::mutex> lk(g_present_pic_mu);
  // Dedup by functor handle: the view tree may be drawn more than once per
  // frame (force-record + overlay passes), but each functor must be drawn
  // exactly ONCE per replay — a second draw_vk before the first's post_draw_vk
  // trips AwDrawFnImpl's !scoped_secondary_cb_draw_ DCHECK. Keep the latest.
  for (PresentFunctor& pf : g_present_functors_ready) {
    if (pf.functor == functor) {
      pf.matrix = c->getTotalMatrix();
      pf.clip = clip;
      return;
    }
  }
  g_present_functors_ready.push_back({functor, c->getTotalMatrix(), clip});
}
// Called each frame after overlays (UI thread): finalize the picture into
// `ready`.
extern "C" void acl_graphics_present_finish_record() {
  if (!g_present_defer.load(std::memory_order_relaxed))
    return;
  if (present_walk()) {
    if (g_present_root_rec == 0 || g_present_root_node == nullptr)
      return;
    std::vector<DisplayItem> items = recorder_of(g_present_root_rec)->finish();
    // keep the node's own copy (child refs) for parity
    g_present_root_node->set_content(items,
                                     g_present_root_node->content()->picture);
    std::lock_guard<std::mutex> lk(g_present_pic_mu);
    g_present_dl_ready = std::move(items);
    return;
  }
  if (g_present_recorder == nullptr)
    return;
  sk_sp<SkPicture> pic = g_present_recorder->finishRecordingAsPicture();
  if (present_defer_debug())
    std::fprintf(stderr, "[acl.present] finish_record: picture=%p ops=%d\n",
                 static_cast<void*>(pic.get()),
                 pic ? pic->approximateOpCount(true) : -1);
  std::lock_guard<std::mutex> lk(g_present_pic_mu);
  g_present_picture_ready = std::move(pic);
}
// Snapshot ready->rendering, on the UI thread at RenderThread post time (Step
// 3), or just before replay (Step 1/2 synchronous). Hands the current frame's
// immutable picture to the RT.
extern "C" void acl_graphics_present_take_for_render() {
  std::lock_guard<std::mutex> lk(g_present_pic_mu);
  if (present_walk()) {
    g_present_dl_rendering =
        g_present_dl_ready;  // vector copy: stable top-level for the RT walk
    return;
  }
  g_present_picture_rendering = g_present_picture_ready;
  g_present_functors_rendering = g_present_functors_ready;
}
// Called from gpu_end_frame (RenderThread, before flush): replay the taken
// present picture, then draw each WebView functor directly onto the GPU canvas
// (so its snap handler fires — see PresentFunctor).
extern "C" void acl_graphics_present_replay_onto(void* sk_canvas) {
  if (!g_present_defer.load(std::memory_order_relaxed))
    return;
  if (present_walk()) {
    std::vector<DisplayItem> dl;
    {
      std::lock_guard<std::mutex> lk(g_present_pic_mu);
      dl = g_present_dl_rendering;
    }
    auto* c = reinterpret_cast<SkCanvas*>(sk_canvas);
    if (present_defer_debug())
      std::fprintf(stderr,
                   "[acl.present] replay_onto (walk): canvas=%p items=%zu\n",
                   static_cast<void*>(c), dl.size());
    if (c == nullptr)
      return;
    // Walk the present-root's snapshot directly on the GPU canvas. A reused
    // temp root (RT-only, single thread) with the present bounds —
    // draw_rendernode_immediate reads it without touching its refcount. Functor
    // boundaries in the tree now draw on THIS direct canvas, in z-order.
    static AclRenderNode* root = nullptr;
    if (root == nullptr)
      root = new AclRenderNode();  // one instance, reused; refcount stays 1
    root->left = 0;
    root->top = 0;
    root->right = g_present_walk_w;
    root->bottom = g_present_walk_h;
    root->clipToBounds = true;
    root->set_content(std::move(dl), nullptr);
    draw_rendernode_immediate(c, root);
    // release this frame's child refs held by the temp root
    root->set_content({}, nullptr);
    return;
  }
  sk_sp<SkPicture> pic;
  std::vector<PresentFunctor> functors;
  {
    std::lock_guard<std::mutex> lk(g_present_pic_mu);
    pic = g_present_picture_rendering;
    functors = g_present_functors_rendering;
  }
  auto* c = reinterpret_cast<SkCanvas*>(sk_canvas);
  if (present_defer_debug())
    std::fprintf(
        stderr,
        "[acl.present] replay_onto: canvas=%p picture=%p ops=%d functors=%zu\n",
        static_cast<void*>(c), static_cast<void*>(pic.get()),
        pic ? pic->approximateOpCount(true) : -1, functors.size());
  if (c == nullptr)
    return;
  if (pic)
    c->drawPicture(pic);
  for (const PresentFunctor& pf : functors) {
    c->save();
    c->resetMatrix();  // device space for the clip
    c->clipRect(SkRect::Make(pf.clip));
    c->setMatrix(pf.matrix);  // the WebView's transform at record time
    acl_graphics_draw_webview_functor(
        c, pf.functor);  // fires onSnapGpuDrawHandler on the GPU canvas
    c->restore();
  }
}

bool is_recording_canvas(void* p) {
  std::lock_guard<std::mutex> lk(g_rec_mu);
  return g_recorders.find(reinterpret_cast<SkCanvas*>(p)) != g_recorders.end();
}

void draw_texture_layer_immediate(
    SkCanvas* c,
    AclTextureLayer* l);  // defined with TextureLayer

// Apply a node's view-property transform (position + translation + scale/rotate
// about the pivot) — the placement shared by the node's content draw and its
// cast shadow. Does NOT apply clip/alpha.
SkMatrix view_matrix(const AclRenderNode* n) {
  const float w = static_cast<float>(n->right - n->left);
  const float h = static_cast<float>(n->bottom - n->top);
  SkMatrix m =
      SkMatrix::Translate(static_cast<float>(n->left) + n->translationX,
                          static_cast<float>(n->top) + n->translationY);
  if (n->scaleX != 1.0f || n->scaleY != 1.0f || n->rotation != 0.0f) {
    const float px = n->pivotExplicit ? n->pivotX : w * 0.5f;
    const float py = n->pivotExplicit ? n->pivotY : h * 0.5f;
    m.preTranslate(px, py);
    if (n->rotation != 0.0f)
      m.preRotate(n->rotation);
    m.preScale(n->scaleX, n->scaleY);
    m.preTranslate(-px, -py);
  }
  return m;
}
void apply_view_transform(SkCanvas* c, const AclRenderNode* n) {
  c->concat(view_matrix(n));
}

// A node's shadow-casting outline (its ViewOutlineProvider shape) in local
// coords; false = no outline.
bool node_outline_path(const AclRenderNode* n, SkPath* out) {
  if (n->outline_kind == AclRenderNode::OutlineKind::RoundRect &&
      !n->outline_rect.isEmpty()) {
    out->reset();
    if (n->outline_radius > 0.0f)
      out->addRRect(SkRRect::MakeRectXY(n->outline_rect, n->outline_radius,
                                        n->outline_radius));
    else
      out->addRect(n->outline_rect);
    return true;
  }
  if (n->outline_kind == AclRenderNode::OutlineKind::Path &&
      !n->outline_path.isEmpty()) {
    *out = n->outline_path;
    return true;
  }
  return false;
}

// Cast a node's elevation shadow (ambient + spot), mirroring hwui's
// ReorderBarrierDrawables: a light centerd above the top of the screen
// (light_y=0, light_z=500dp, radius=800dp), zParams=(0,0,Z), and ambient/spot
// colors multiplied by the theme shadow alphas (0.039 / 0.19). SkShadowUtils
// tessellates the shadow of the node's outline for that geometry. The caller's
// canvas is in the parent space; this applies the node's view transform so the
// shadow lands under it. No-op unless the node has an outline and Z > 0. Opt
// out with ACL_NO_SHADOWS.
const bool g_shadows_off = std::getenv("ACL_NO_SHADOWS") != nullptr;
void draw_child_shadow(SkCanvas* c, const AclRenderNode* n) {
  if (g_shadows_off)
    return;
  const float z = n->elevation + n->translationZ;
  if (z <= 0.001f)
    return;
  SkPath path;
  if (!node_outline_path(n, &path))
    return;
  SkAutoCanvasRestore acr(c, true);
  apply_view_transform(c, n);
  const SkISize base = c->getBaseLayerSize();
  const float lightX = base.width() > 0 ? base.width() * 0.5f : 640.0f;
  const SkPoint3 zParams = SkPoint3::Make(0.0f, 0.0f, z);
  const SkPoint3 lightPos =
      SkPoint3::Make(lightX, 0.0f, 500.0f);  // dp≈px (a4l presents at scale 1)
  auto mulA = [](int color, float a) {
    const SkColor sc = static_cast<SkColor>(color);
    return SkColorSetA(sc, static_cast<U8CPU>(SkColorGetA(sc) * a + 0.5f));
  };
  const SkColor ambient = mulA(n->ambientShadowColor, 0.039f);
  const SkColor spot = mulA(n->spotShadowColor, 0.19f);
  const uint32_t flags = n->alpha < 1.0f
                             ? SkShadowFlags::kTransparentOccluder_ShadowFlag
                             : SkShadowFlags::kNone_ShadowFlag;
  SkShadowUtils::DrawShadow(c, path, zParams, lightPos, 800.0f, ambient, spot,
                            flags);
}

// The holes `n` and the nodes under it punch, as paths in the space `to_device`
// maps the node's parent into: a node's own flag (its whole rect) and the
// Canvas.punchHole calls its recordings noted. The clips in between are not
// applied, so a hole that a clip trims is reported whole.
void collect_holes(const AclRenderNode* n,
                   const SkMatrix& to_device,
                   std::vector<SkPath>* out,
                   int depth = 0) {
  if (n == nullptr || depth > 64)
    return;
  const SkMatrix m = SkMatrix::Concat(to_device, view_matrix(n));
  const float w = static_cast<float>(n->right - n->left);
  const float h = static_cast<float>(n->bottom - n->top);
  if (n->punch_hole && w > 0 && h > 0)
    out->push_back(SkPath::Rect(SkRect::MakeWH(w, h)).makeTransform(m));
  const std::shared_ptr<const NodeContent> content = n->content();
  for (const DisplayItem& it : content->items) {
    if (it.kind == DisplayItem::Kind::Hole)
      out->push_back(it.hole.makeTransform(m));
    else if (it.kind == DisplayItem::Kind::Child)
      collect_holes(it.child.get(), SkMatrix::Concat(m, it.matrix), out,
                    depth + 1);
  }
}

// Walk a RenderNode's display list onto `c` NOW, applying the node's position +
// transform + clip + alpha (the properties the View/Compose set via the
// RenderNode setters). This is hwui's tree walk: own-op segments are replayed
// in order, and each child/texture-layer BOUNDARY is resolved LIVE at its
// recorded position — recursing into the child's CURRENT display list, or
// compositing the layer's CURRENT frame. So a settled subtree (a cached Compose
// layer, an animating TextureView) shows its latest content every frame with no
// parent re-record. Reads the node's current transform too, so an animated
// property takes effect immediately. Legacy leaf/deferred nodes with a single
// `picture` and no boundaries fall through to a plain drawPicture.
void draw_rendernode_immediate(SkCanvas* c, AclRenderNode* n) {
  if (c == nullptr || n == nullptr)
    return;
  // A punch-hole node (the video SurfaceView) draws NO content of its own
  // (empty display list) but must still run — to clear its rect transparent so
  // the video plane below shows through. So don't take the empty-node fast-out
  // when punch_hole is set.
  // One snapshot for the whole visit: the UI thread may publish new content
  // for this node at any point from here on.
  const std::shared_ptr<const NodeContent> content = n->content();
  if (content->items.empty() && content->picture == nullptr && !n->punch_hole)
    return;
  const float w = static_cast<float>(n->right - n->left);
  const float h = static_cast<float>(n->bottom - n->top);
  SkAutoCanvasRestore acr(c, true);
  const SkMatrix parent_ctm = c->getTotalMatrix();
  apply_view_transform(c, n);
  if (n->clipToBounds && w > 0 && h > 0)
    c->clipRect(SkRect::MakeWH(w, h));
  // clipToOutline: clip the node's content + children to its
  // ViewOutlineProvider shape (rounded rect or convex path), antialiased —
  // Material cards/buttons/rounded images. Applied in the node's transformed
  // local space, so it scales/rotates with the content (like clipToBounds).
  if (n->clipToOutline && n->outline_kind != AclRenderNode::OutlineKind::None) {
    if (n->outline_kind == AclRenderNode::OutlineKind::RoundRect &&
        !n->outline_rect.isEmpty()) {
      if (n->outline_radius > 0.0f)
        c->clipRRect(SkRRect::MakeRectXY(n->outline_rect, n->outline_radius,
                                         n->outline_radius),
                     true);
      else
        c->clipRect(n->outline_rect, true);
    } else if (n->outline_kind == AclRenderNode::OutlineKind::Path &&
               !n->outline_path.isEmpty()) {
      c->clipPath(n->outline_path, true);
    }
  }
  // A layer is needed for group alpha AND/OR a RenderEffect (blur etc.): render
  // the node's content into an offscreen and composite it through the effect +
  // alpha. The filter applies in the node's transformed local space (so a
  // scaled node scales its blur too).
  //
  // A compositing layer the app asked for (layerType 2) is the node's own
  // size, holds only what the node draws, and is composited with the layer's
  // paint. What the node draws with a blend mode that reads the destination (a
  // fade made with DST_IN or DST_OUT) then works on the node's own pixels:
  // drawn straight onto the parent it cut into what was already there. Not for
  // a node that holds a WebView functor, which draws onto the frame itself.
  bool own_layer = n->layerType == 2 && w > 0 && h > 0;
  if (own_layer)
    for (const DisplayItem& it : content->items)
      own_layer = own_layer && it.kind != DisplayItem::Kind::Functor;
  if (own_layer) {
    // A hole punched under the layer clears the layer, and what the layer is
    // composited onto would still be there where the hole should be. The hole
    // is punched in that first, as hwui does when it composites a layer that
    // has one; what the layer draws over its hole then lands on top.
    if (g_holes_punched.load(std::memory_order_relaxed)) {
      std::vector<SkPath> holes;
      collect_holes(n, parent_ctm, &holes);
      if (!holes.empty()) {
        SkAutoCanvasRestore hcr(c, true);
        c->resetMatrix();
        SkPaint hp;
        hp.setBlendMode(SkBlendMode::kSrc);
        hp.setColor(SK_ColorTRANSPARENT);
        for (const SkPath& hole : holes)
          c->drawPath(hole, hp);
      }
    }
    SkPaint lp;
    lp.setAlphaf(n->alpha * static_cast<float>(n->layerAlpha) / 255.0f);
    lp.setBlendMode(n->layerBlend);
    lp.setColorFilter(n->layer_color_filter());
    if (n->render_effect != nullptr)
      lp.setImageFilter(n->render_effect);
    const SkRect bounds = SkRect::MakeWH(w, h);
    c->saveLayer(&bounds, &lp);
    c->clipRect(bounds);
  } else if (n->alpha < 1.0f || n->render_effect != nullptr) {
    SkPaint lp;
    lp.setAlphaf(n->alpha);
    if (n->render_effect != nullptr)
      lp.setImageFilter(n->render_effect);
    c->saveLayer(nullptr, &lp);
  }
  // Video SurfaceView hole-punch: overwrite this node's rect with transparent
  // (kSrc, not kClear, so it works inside a saveLayer) BEFORE its (empty)
  // content, at this z-position. The app's opaque bg was drawn earlier; the UI
  // drawn after this node composites on top. The ARGB toplevel +
  // subsurface-below then reveal the video through the hole. (See
  // acl_graphics_set_punch_hole / the wm HW plane.)
  if (n->punch_hole && w > 0 && h > 0) {
    SkPaint hp;
    hp.setBlendMode(SkBlendMode::kSrc);
    // ACL_PUNCH_DEBUG: opaque magenta instead of transparent, to check whether
    // the clear survives to the final toplevel buffer (magenta = clear works,
    // black = overdrawn/not surviving).
    hp.setColor(std::getenv("ACL_PUNCH_DEBUG") != nullptr
                    ? 0x80FF00FFu
                    : SK_ColorTRANSPARENT);
    c->drawRect(SkRect::MakeWH(w, h), hp);
    static int punch_dbg = 0;
    if (std::getenv("ACL_MC_DIAG") != nullptr && (punch_dbg++ % 60 == 0)) {
      const SkMatrix m = c->getTotalMatrix();
      __android_log_print(4, "acl.punch",
                          "punch-hole clear #%d node wxh=%.0fx%.0f "
                          "ctm=[%.1f,%.1f tx=%.1f ty=%.1f]",
                          punch_dbg, w, h, m.getScaleX(), m.getScaleY(),
                          m.getTranslateX(), m.getTranslateY());
    }
  }
  static const bool walk_dbg = std::getenv("ACL_WALK_DEBUG") != nullptr;
  static std::atomic<int> walk_dbg_budget{400};
  if (walk_dbg && walk_dbg_budget.fetch_sub(1, std::memory_order_relaxed) > 0) {
    int np = 0, nc = 0, nl = 0;
    for (const DisplayItem& it : content->items)
      (it.kind == DisplayItem::Kind::Picture ? np
       : it.kind == DisplayItem::Kind::Child ? nc
                                             : nl)++;
    // The items in drawing order: p = picture, c = child node, h = the note
    // of a hole, l = layer or functor.
    char order[33] = {0};
    for (std::size_t i = 0; i < content->items.size() && i < 32; ++i) {
      const DisplayItem::Kind k = content->items[i].kind;
      order[i] = k == DisplayItem::Kind::Picture ? 'p'
                 : k == DisplayItem::Kind::Child ? 'c'
                 : k == DisplayItem::Kind::Hole  ? 'h'
                                                 : 'l';
    }
    std::fprintf(stderr,
                 "[acl.walk] node ltrb=(%d,%d,%d,%d) alpha=%.2f clip=%d dl=%zu "
                 "(pic=%d child=%d layer=%d) order=%s punch=%d pic=%p\n",
                 n->left, n->top, n->right, n->bottom, n->alpha,
                 n->clipToBounds, content->items.size(), np, nc, nl, order,
                 n->punch_hole ? 1 : 0,
                 static_cast<void*>(content->picture.get()));
  }
  if (!content->items.empty()) {
    const std::vector<DisplayItem>& dl = content->items;
    for (std::size_t i = 0; i < dl.size();) {
      const DisplayItem& it = dl[i];
      // A run of consecutive Z-ordered child boundaries (an enableZ region):
      // draw them sorted by Z (elevation + translationZ), shadows first (under
      // all content), then content in ascending Z so higher children draw on
      // top. Reproduces hwui's reorder barrier for Material elevation.
      if (it.kind == DisplayItem::Kind::Child && it.z_ordered) {
        std::size_t j = i;
        std::vector<const DisplayItem*> grp;
        while (j < dl.size() && dl[j].kind == DisplayItem::Kind::Child &&
               dl[j].z_ordered)
          grp.push_back(&dl[j++]);
        std::stable_sort(
            grp.begin(), grp.end(),
            [](const DisplayItem* a, const DisplayItem* b) {
              return (a->child->elevation + a->child->translationZ) <
                     (b->child->elevation + b->child->translationZ);
            });
        for (const DisplayItem* g : grp) {
          SkAutoCanvasRestore bcr(c, true);
          c->concat(g->matrix);
          draw_child_shadow(c, g->child.get());
        }
        for (const DisplayItem* g : grp) {
          SkAutoCanvasRestore bcr(c, true);
          if (g->has_clip)
            c->clipRect(g->clip);
          c->concat(g->matrix);
          draw_rendernode_immediate(c, g->child.get());
        }
        i = j;
        continue;
      }
      switch (it.kind) {
        case DisplayItem::Kind::Picture:
          if (it.picture)
            c->drawPicture(it.picture);
          break;
        case DisplayItem::Kind::Hole:
          break;  // drawn by the picture it is in; see collect_holes
        case DisplayItem::Kind::Child: {
          SkAutoCanvasRestore bcr(c, true);
          if (it.has_clip)
            c->clipRect(it.clip);
          c->concat(it.matrix);  // node-local CTM at the boundary (composed
                                 // with the walk CTM)
          draw_rendernode_immediate(c, it.child.get());
          break;
        }
        case DisplayItem::Kind::Layer: {
          SkAutoCanvasRestore bcr(c, true);
          if (it.has_clip)
            c->clipRect(it.clip);
          c->concat(it.matrix);
          draw_texture_layer_immediate(c, it.layer);
          break;
        }
        case DisplayItem::Kind::Functor: {
          // WebView Vulkan functor at its z-position: draw straight onto the
          // GPU canvas `c` (the walk runs on it at present), so
          // onSnapGpuDrawHandler fires and Chromium records into the frame's
          // secondary command buffer here — in-order, so overlays walked after
          // this compose on top.
          SkAutoCanvasRestore bcr(c, true);
          if (it.has_clip)
            c->clipRect(it.clip);
          c->concat(it.matrix);
          static const bool zdbg = std::getenv("ACL_WEBVIEW_ZDEBUG") != nullptr;
          if (zdbg) {
            static std::atomic<int> n_fx{0};
            if (n_fx.fetch_add(1, std::memory_order_relaxed) % 120 == 0) {
              const SkIRect cb = c->getDeviceClipBounds();
              std::fprintf(
                  stderr, "[acl.wvz] functor %d in-order clip=(%d,%d,%d,%d)\n",
                  it.functor, cb.fLeft, cb.fTop, cb.fRight, cb.fBottom);
            }
          }
          acl_graphics_draw_webview_functor(c, it.functor);
          break;
        }
      }
      ++i;
    }
  } else if (content->picture) {
    c->drawPicture(content->picture);  // (may be null for a punch-hole node —
                                       // nothing to draw beyond the clear)
  }
}

// A deferred reference to a child RenderNode, recorded into a PARENT's picture.
// Its onDraw runs at REPLAY time and resolves the child's CURRENT picture — so
// an independently-updated Compose layer shows its latest content, instead of
// the stale copy that flattening (drawPicture at parent-record time) would
// cache (the "settled layers replay empty" blank). Holds a ref so the node
// outlives the parent picture that references it.
class AclRenderNodeDrawable : public SkDrawable {
 public:
  explicit AclRenderNodeDrawable(AclRenderNode* n) : node_(sk_ref_sp(n)) {}

 protected:
  SkRect onGetBounds() override {
    return SkRect::MakeLTRB(
        static_cast<float>(node_->left), static_cast<float>(node_->top),
        static_cast<float>(node_->right), static_cast<float>(node_->bottom));
  }
  void onDraw(SkCanvas* c) override {
    draw_rendernode_immediate(c, node_.get());
  }

 private:
  sk_sp<AclRenderNode> node_;
};

// Replay a child RenderNode onto `c`. If `c` is a parent's recording canvas (an
// SkPictureRecorder), record a deferred drawable so the child resolves at
// replay time; onto the GPU/immediate canvas, draw it now.
void draw_rendernode(SkCanvas* c, AclRenderNode* n) {
  if (c == nullptr || n == nullptr)
    return;
  if (is_recording_canvas(c)) {
    auto d = sk_make_sp<AclRenderNodeDrawable>(n);
    c->drawDrawable(d.get());
  } else {
    draw_rendernode_immediate(c, n);
  }
}

// Such a frame while graphics_jni holds it: an XBGR8888 one in `f`, or one as
// it is in `y`. The fds are graphics_jni's own copies. The producer's release
// runs once, when the last holder lets go, on whatever thread that is.
struct AclStBuffer {
  AclStFrame f{-1, 0, 0, 0, 0, 0, 0};
  bool yuv = false;
  AclStYuvFrame y{};
  void (*release)(void*) = nullptr;
  void* release_ctx = nullptr;
  AclStBuffer() {
    for (int& fd : y.fd)
      fd = -1;
  }
  AclStBuffer(const AclStBuffer&) = delete;
  AclStBuffer& operator=(const AclStBuffer&) = delete;
  ~AclStBuffer() {
    if (f.fd >= 0)
      ::close(f.fd);
    for (int fd : y.fd) {
      if (fd >= 0)
        ::close(fd);
    }
    if (release != nullptr)
      release(release_ctx);
  }
};

// ── SurfaceTexture + TextureView hardware layer (ADR-4: hwui dropped, render
// stack re-owned) ───── android.graphics.SurfaceTexture is a producer/consumer
// image stream; a TextureView composites its latest frame through a "texture
// layer". acl has no GLConsumer / BufferQueue+GL_TEXTURE_EXTERNAL_OES pipeline
// — in the re-owned render model a produced frame is an ordinary SkImage: the
// producer sets `pending`, updateTexImage latches pending->current, and the
// TextureLayer draws `current` into the display list as a resolve-at-replay
// SkDrawable (exactly like AclRenderNodeDrawable, so the layer shows its LATEST
// frame at present time, not a stale record-time copy). Clean-room:
// SurfaceTexture / TextureView SDK semantics only; no AOSP GLConsumer, no the
// predecessor. The producer half (Surface.lockCanvas / GL / MediaCodec feeding
// set_frame) is staged separately; until it exists a TextureView draws blank
// but never crashes the View traversal (the reason a bare UnsatisfiedLinkError
// here took the whole draw down).
struct AclSurfaceTexture {
  std::mutex mu;
  sk_sp<SkImage>
      pending;  // most-recent produced frame (producer thread; Stage 2 seam)
  sk_sp<SkImage> current;  // latched frame (updateTexImage: pending -> current)
  // A decoder's frame, in place of an image: drawn from its dma-buf
  // (draw_texture_layer_immediate). Latched like `pending`; at most one of
  // `current` and `current_buf` is set.
  std::shared_ptr<AclStBuffer> pending_buf, current_buf;
  jlong pending_ts = 0;
  int def_w = 0, def_h = 0;  // setDefaultBufferSize
  jlong timestamp = 0;       // ns of the latched frame
  int tex_name = 0;          // GL texture name (nativeInit/attachToGLContext)
  // The decoder frame bound to `tex_name` in the app's GL (updateTexImage),
  // the a4l handle that keeps its EGLImage, and the frame bound before it,
  // kept one frame longer: GPU work the app issued may still read it. The
  // app's GL thread, under `mu`.
  std::shared_ptr<AclStBuffer> gl_buf, gl_prev_buf;
  void* gl_image = nullptr;
  // The app's GL refused a frame as it is: frames come converted from then
  // on (acl_graphics_surfacetexture_wants_yuv).
  bool yuv_refused = false;
  // Likewise the present device, drawing it for a TextureView.
  bool yuv_draw_refused = false;
  bool detached = false;  // detachFromGLContext state
  bool released = false;
  // Its id for a4l (acl_graphics_surfacetexture_id): never given to another.
  uint64_t id = 0;
  jobject weak_self = nullptr;  // global ref to WeakReference<SurfaceTexture>
                                // (frame-available; staged)

  // Producer seam (Stage 2): hand the stream a freshly produced frame.
  void set_frame(sk_sp<SkImage> img, jlong ts) {
    std::shared_ptr<AclStBuffer> old;  // let go of outside the lock
    std::lock_guard<std::mutex> lk(mu);
    pending = std::move(img);
    old = std::move(pending_buf);
    timestamp = ts;
  }
  // Consumer: latch the newest produced frame (updateTexImage /
  // TextureLayer.update). A decoder's frame is latched once; the next
  // replaces it.
  void latch() {
    std::shared_ptr<AclStBuffer> old;  // let go of outside the lock
    std::lock_guard<std::mutex> lk(mu);
    if (pending_buf) {
      old = std::move(current_buf);
      current_buf = std::move(pending_buf);
      current = nullptr;
      timestamp = pending_ts;
    } else if (pending) {
      current = pending;
      old = std::move(current_buf);
    }
  }
  sk_sp<SkImage> snapshot() {
    std::lock_guard<std::mutex> lk(mu);
    return current;
  }
  std::shared_ptr<AclStBuffer> snapshot_buf() {
    std::lock_guard<std::mutex> lk(mu);
    return current_buf;
  }
};

// The SurfaceTextures that exist (nativeInit to nativeFinalize), and their
// ids. a4l sends a frame by id, so one meant for a SurfaceTexture that is
// gone is dropped, even when a new one has been made at its address.
std::mutex g_st_live_mu;
std::unordered_set<AclSurfaceTexture*> g_st_live;
std::unordered_map<uint64_t, AclSurfaceTexture*> g_st_by_id;
uint64_t g_st_next_id = 0;  // under g_st_live_mu
// The live SurfaceTexture with id `id`, or null. Under g_st_live_mu.
AclSurfaceTexture* st_by_id(jlong id) {
  const auto it = g_st_by_id.find(static_cast<uint64_t>(id));
  return it != g_st_by_id.end() ? it->second : nullptr;
}

// A TextureView's hardware layer: binds a SurfaceTexture + the layer's
// size/alpha. Java wraps the handle in a VirtualRefBasePtr (inc/decStrong), so
// it MUST be a VirtualLightRefBase or the wrapper dereferences a bad vtable and
// SIGSEGVs — the same trap as HardwareRendererObserver. It is freed by the
// wrapper's final decStrong, so nothing here deletes it.
struct AclTextureLayer : public VirtualLightRefBase {
  AclSurfaceTexture* st = nullptr;  // NOT owned (the SurfaceTexture outlives
                                    // the layer, held Java-side)
  int width = 0, height = 0;
  float alpha = 1.0f;
};

inline AclSurfaceTexture* stex(jlong h) {
  return reinterpret_cast<AclSurfaceTexture*>(h);
}
inline AclTextureLayer* tlayer(jlong h) {
  return reinterpret_cast<AclTextureLayer*>(h);
}

// a4l's EGL for a decoder frame in the app's own GL
// (acl_graphics_set_st_gl_hooks).
using StGlBindFn = void* (*)(int,
                             int,
                             uint32_t,
                             uint32_t,
                             uint32_t,
                             uint32_t,
                             uint32_t,
                             uint64_t);
using StGlUnbindFn = void (*)(void*);
using StGlBindYuvFn = void* (*)(int, const AclStYuvFrame*);
std::atomic<StGlBindFn> g_st_gl_bind{nullptr};
std::atomic<StGlUnbindFn> g_st_gl_unbind{nullptr};
std::atomic<StGlBindYuvFn> g_st_gl_bind_yuv{nullptr};

// Bind the latched decoder frame to the app's external texture, in the GL
// context current on this thread, unless it is bound already. App's GL
// thread (updateTexImage, attachToGLContext).
void st_gl_bind_current(AclSurfaceTexture* st) {
  const StGlBindFn bind = g_st_gl_bind.load(std::memory_order_acquire);
  const StGlUnbindFn unbind = g_st_gl_unbind.load(std::memory_order_acquire);
  if (bind == nullptr || unbind == nullptr)
    return;
  std::shared_ptr<AclStBuffer> buf;
  int tex = 0;
  {
    std::lock_guard<std::mutex> lk(st->mu);
    if (st->detached || st->released || st->tex_name <= 0 || !st->current_buf ||
        st->current_buf == st->gl_buf)
      return;
    buf = st->current_buf;
    tex = st->tex_name;
  }
  void* image = nullptr;
  if (buf->yuv) {
    if (const StGlBindYuvFn bind_yuv =
            g_st_gl_bind_yuv.load(std::memory_order_acquire))
      image = bind_yuv(tex, &buf->y);
    if (image == nullptr) {
      // The next frames come converted; this one stays unshown.
      {
        std::lock_guard<std::mutex> lk(st->mu);
        st->yuv_refused = true;
      }
      std::fprintf(stderr,
                   "acl-graphics: the app's GL did not take a decoder frame "
                   "(format 0x%x, modifier 0x%llx); frames are converted\n",
                   buf->y.drm_format,
                   static_cast<unsigned long long>(buf->y.modifier));
      return;
    }
  } else {
    image = bind(tex, buf->f.fd, buf->f.width, buf->f.height, buf->f.stride,
                 buf->f.offset, buf->f.drm_format, buf->f.modifier);
  }
  if (image == nullptr) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true))
      std::fprintf(stderr,
                   "acl-graphics: a SurfaceTexture frame was not bound to the "
                   "app's GL texture\n");
    return;
  }
  void* old_image = nullptr;
  std::shared_ptr<AclStBuffer> old;  // let go of outside the lock
  {
    std::lock_guard<std::mutex> lk(st->mu);
    old_image = st->gl_image;
    old = std::move(st->gl_prev_buf);
    st->gl_prev_buf = std::move(st->gl_buf);
    st->gl_buf = std::move(buf);
    st->gl_image = image;
  }
  if (old_image != nullptr)
    unbind(old_image);
}

// Let go of what is bound in the app's GL: the image and both frames. Any
// thread; the texture keeps its last contents until it is bound again.
void st_gl_drop(AclSurfaceTexture* st) {
  void* image = nullptr;
  std::shared_ptr<AclStBuffer> a, b;  // let go of outside the lock
  {
    std::lock_guard<std::mutex> lk(st->mu);
    image = st->gl_image;
    st->gl_image = nullptr;
    a = std::move(st->gl_buf);
    b = std::move(st->gl_prev_buf);
  }
  if (image != nullptr) {
    if (const StGlUnbindFn unbind =
            g_st_gl_unbind.load(std::memory_order_acquire))
      unbind(image);
  }
}

// SurfaceTexture.mSurfaceTexture (long) — where nativeInit stashes the
// AclSurfaceTexture*.
jfieldID g_st_field = nullptr;
AclSurfaceTexture* st_from(JNIEnv* env, jobject thiz) {
  if (g_st_field == nullptr || thiz == nullptr)
    return nullptr;
  return reinterpret_cast<AclSurfaceTexture*>(
      env->GetLongField(thiz, g_st_field));
}

// DIAG (acl_graphics_profile): SurfaceTextures created; texture-layer draws
// with a frame vs blank.
std::atomic<std::uint64_t> g_st_created{0}, g_tl_frames{0}, g_tl_blanks{0};
std::atomic<std::uint64_t> g_st_produced{
    0};  // produced SurfaceTexture frames (drives re-record)

// SurfaceTexture.postEventFromNative(WeakReference) — the frame-available
// notify. Firing it makes a TextureView invalidate() and re-record its display
// list, so the resolve-at-replay layer drawable (which SkPictureRecorder
// snapshots at record time, NOT at replay) picks up each new produced frame AND
// the layer's real size. Without it a settled tree (ACL_FORCE_RECORD=0) shows
// the first snapshot forever (blank 0x0). Cached at nativeInit; the notify may
// run on a producer/donor thread, so it attaches to the VM if needed.
JavaVM* g_st_vm = nullptr;
jclass g_st_class = nullptr;    // global ref to android.graphics.SurfaceTexture
jmethodID g_st_post = nullptr;  // static postEventFromNative(WeakReference)
// Detaches, at its exit, a thread st_post_env attached. ART aborts when a
// thread it knows exits attached, after letting other thread-exit
// destructors run first, so this one runs in time.
pthread_key_t g_st_attached_key;
pthread_once_t g_st_attached_once = PTHREAD_ONCE_INIT;
void st_detach_at_exit(void* vm) {
  static_cast<JavaVM*>(vm)->DetachCurrentThread();
}

// The calling thread's JNIEnv for posting frame-available, attaching it if
// it is not. A thread attached here (a codec's timed-release thread, a
// producer's) stays attached for its later frames and is detached when it
// exits: a codec's thread exits when the app releases the codec.
JNIEnv* st_post_env() {
  if (g_st_vm == nullptr || g_st_post == nullptr)
    return nullptr;
  JNIEnv* env = nullptr;
  if (g_st_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
      JNI_OK) {
    pthread_once(&g_st_attached_once, [] {
      pthread_key_create(&g_st_attached_key, &st_detach_at_exit);
    });
    if (g_st_vm->AttachCurrentThreadAsDaemon(&env, nullptr) != JNI_OK)
      return nullptr;
    pthread_setspecific(g_st_attached_key, g_st_vm);
  }
  return env;
}
// Post frame-available through `weak`, a global ref of this thread's own to
// a SurfaceTexture's WeakReference, and let go of it.
void post_frame_available(JNIEnv* env, jobject weak) {
  if (env == nullptr || weak == nullptr)
    return;
  env->CallStaticVoidMethod(g_st_class, g_st_post, weak);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteGlobalRef(weak);
}

}  // namespace
// The present device's import of a decoder's frame (gpu_dmabuf.cpp).
sk_sp<SkImage> acl_gpu_import_frame(GrDirectContext* ctx,
                                    int fd,
                                    uint32_t width,
                                    uint32_t height,
                                    uint32_t stride,
                                    uint32_t offset,
                                    uint32_t drm_format,
                                    uint64_t modifier,
                                    std::shared_ptr<void> keep,
                                    bool alpha = false);
// Hand a frame's texture back for the converter's next frame (gpu_dmabuf.cpp).
void acl_gpu_release_frame(GrDirectContext* ctx, const sk_sp<SkImage>& img);
// A decoder's frame as it is, drawn by the present device (gpu_dmabuf.cpp).
bool acl_gpu_draws_yuv();
bool acl_gpu_takes_yuv(uint32_t drm_format,
                       uint64_t modifier,
                       uint32_t plane_count);
sk_sp<SkImage> acl_gpu_import_yuv(GrDirectContext* ctx,
                                  const AclStYuvFrame& y,
                                  std::shared_ptr<void> keep);
namespace {

// DRM_FORMAT_XRGB8888 and ARGB8888: blue first in memory.
bool frame_is_bgr(uint32_t drm_format) {
  return drm_format == 0x34325258 || drm_format == 0x34325241;
}
// DRM_FORMAT_ARGB8888 and ABGR8888.
bool frame_has_alpha(uint32_t drm_format) {
  return drm_format == 0x34325241 || drm_format == 0x34324241;
}

// A decoder's frame as pixels: the dma-buf mapped and copied, for a canvas
// that is not the present device's (software present, or a GPU import the
// driver refused). Null if it cannot be mapped.
// With `alpha`, a format that has alpha keeps it.
sk_sp<SkImage> st_frame_raster(const AclStFrame& f, bool alpha = false) {
  // Linear only: the CPU cannot read a tiled layout.
  if (f.modifier != 0 || f.stride < f.width * 4)
    return nullptr;
  const size_t len =
      static_cast<size_t>(f.offset) + static_cast<size_t>(f.stride) * f.height;
  void* map = ::mmap(nullptr, len, PROT_READ, MAP_SHARED, f.fd, 0);
  if (map == MAP_FAILED)
    return nullptr;
  // DMA_BUF_IOCTL_SYNC (linux/dma-buf.h), around the read.
  struct Sync {
    uint64_t flags;
  };
  constexpr unsigned long kSync = _IOW('b', 0, Sync);
  constexpr uint64_t kRead = 1, kStart = 0, kEnd = 4;
  Sync sync{kStart | kRead};
  ::ioctl(f.fd, kSync, &sync);
  const SkImageInfo info =
      SkImageInfo::Make(static_cast<int>(f.width), static_cast<int>(f.height),
                        frame_is_bgr(f.drm_format) ? kBGRA_8888_SkColorType
                        : alpha                    ? kRGBA_8888_SkColorType
                                                   : kRGB_888x_SkColorType,
                        alpha ? kPremul_SkAlphaType : kOpaque_SkAlphaType);
  sk_sp<SkImage> img = SkImage::MakeRasterCopy(
      SkPixmap(info, static_cast<const uint8_t*>(map) + f.offset, f.stride));
  sync.flags = kEnd | kRead;
  ::ioctl(f.fd, kSync, &sync);
  ::munmap(map, len);
  return img;
}

// The image made of each SurfaceTexture's latched decoder frame, so a frame
// drawn again is not imported or copied again. A texture image belongs to the
// present thread: one is only made, replaced or dropped there, when the
// canvas is the present device's. An entry outlives its SurfaceTexture until
// the next such draw.
struct StFrameImage {
  std::shared_ptr<AclStBuffer> buf;
  sk_sp<SkImage> img;
  GrDirectContext* ctx = nullptr;  // null: a pixel copy
  SkRect src;                      // the picture in `img`
};
std::mutex g_st_images_mu;
std::unordered_map<const AclSurfaceTexture*, StFrameImage> g_st_images;

// The image for a SurfaceTexture's latched decoder frame on `c`, and in
// `*src` the picture's part of it: all of a converted frame, the crop of a
// frame as it is.
sk_sp<SkImage> st_frame_image(SkCanvas* c,
                              AclSurfaceTexture* st,
                              const std::shared_ptr<AclStBuffer>& buf,
                              SkRect* src) {
  GrDirectContext* gpu = GrAsDirectContext(c->recordingContext());
  std::lock_guard<std::mutex> lk(g_st_images_mu);
  {
    // Entries of SurfaceTextures that are gone, those this thread may drop.
    std::lock_guard<std::mutex> live(g_st_live_mu);
    for (auto it = g_st_images.begin(); it != g_st_images.end();) {
      if ((it->second.ctx == nullptr || it->second.ctx == gpu) &&
          g_st_live.count(const_cast<AclSurfaceTexture*>(it->first)) == 0) {
        acl_gpu_release_frame(it->second.ctx, it->second.img);
        it = g_st_images.erase(it);
      } else {
        ++it;
      }
    }
  }
  // A pixel copy draws on any canvas, so a frame the import failed for is
  // not imported again on every draw.
  StFrameImage& e = g_st_images[st];
  if (e.buf == buf && e.img && (e.ctx == gpu || e.ctx == nullptr)) {
    *src = e.src;
    return e.img;
  }
  if (buf->yuv) {
    // A frame as it is: drawn by the present device, or not at all. One it
    // will not take leaves the last frame up and has the frames after it
    // converted.
    sk_sp<SkImage> img =
        gpu != nullptr ? acl_gpu_import_yuv(gpu, buf->y, buf) : nullptr;
    if (!img) {
      bool first = false;
      {
        std::lock_guard<std::mutex> slk(st->mu);
        first = !st->yuv_draw_refused;
        st->yuv_draw_refused = true;
      }
      if (first)  // frames already on their way are refused quietly
        std::fprintf(stderr,
                     "acl-graphics: the present device did not take a decoder "
                     "frame (format 0x%x, modifier 0x%llx); frames are "
                     "converted\n",
                     buf->y.drm_format,
                     static_cast<unsigned long long>(buf->y.modifier));
      if (e.img && (e.ctx == gpu || e.ctx == nullptr)) {
        *src = e.src;
        return e.img;
      }
      return nullptr;
    }
    if (e.ctx != nullptr && e.ctx != gpu)
      return img;                         // held for another canvas; see below
    acl_gpu_release_frame(e.ctx, e.img);  // the frame this one replaces
    *src = SkRect::MakeXYWH(
        static_cast<float>(buf->y.crop_x), static_cast<float>(buf->y.crop_y),
        static_cast<float>(buf->y.width), static_cast<float>(buf->y.height));
    e = StFrameImage{buf, img, gpu, *src};
    return img;
  }
  // ACL_SURFACETEXTURE_COPY: copy the pixels on the present device too, to
  // try the copy where the import works.
  static const bool copy = std::getenv("ACL_SURFACETEXTURE_COPY") != nullptr;
  sk_sp<SkImage> img;
  if (gpu != nullptr && !copy)
    img = acl_gpu_import_frame(gpu, buf->f.fd, buf->f.width, buf->f.height,
                               buf->f.stride, buf->f.offset, buf->f.drm_format,
                               buf->f.modifier, buf);
  static std::atomic<bool> said{false};
  if (gpu != nullptr && !copy && !img && !said.exchange(true))
    std::fprintf(stderr,
                 "acl-graphics: a SurfaceTexture frame was not imported on "
                 "the GPU; its pixels are copied\n");
  GrDirectContext* made_on = img ? gpu : nullptr;
  if (!img)
    img = st_frame_raster(buf->f);
  if (img)
    *src = SkRect::MakeWH(static_cast<float>(img->width()),
                          static_cast<float>(img->height()));
  // A texture image held for another canvas stays where it is: it may only
  // be dropped on the present thread. This one is not kept.
  if (e.ctx != nullptr && made_on != e.ctx)
    return img;
  acl_gpu_release_frame(e.ctx, e.img);  // the frame this one replaces
  e = StFrameImage{buf, img, made_on, *src};
  return img;
}

// The picture of a hardware Bitmap (Bitmap.wrapHardwareBuffer), in the memory
// of the HardwareBuffer. Shared by the Bitmap and the draws recorded of it.
struct AclFrame {
  std::shared_ptr<AclStBuffer> buf;
};

// The texture made of each such picture, for the next draw of it. Present
// thread only, as g_st_images' are. One goes when its Bitmap and the draws are
// gone, or when another picture in the same memory is drawn.
struct FrameTexture {
  std::weak_ptr<AclFrame> frame;
  ino_t memory = 0;
  sk_sp<SkImage> img;
};

sk_sp<SkImage> frame_image(SkCanvas* c,
                           const std::shared_ptr<AclFrame>& frame) {
  const AclStFrame& f = frame->buf->f;
  const bool alpha = frame_has_alpha(f.drm_format);
  GrDirectContext* gpu = GrAsDirectContext(c->recordingContext());
  if (gpu == nullptr)
    return st_frame_raster(f, alpha);
  static std::vector<FrameTexture> textures;
  static GrDirectContext* made_on = nullptr;
  if (made_on != gpu) {
    textures.clear();
    made_on = gpu;
  }
  for (const FrameTexture& t : textures)
    if (t.frame.lock() == frame)
      return t.img;
  struct stat st{};
  if (::fstat(f.fd, &st) != 0)
    return nullptr;
  for (auto it = textures.begin(); it != textures.end();) {
    if (!it->frame.expired() && it->memory != st.st_ino) {
      ++it;
      continue;
    }
    acl_gpu_release_frame(gpu, it->img);
    it = textures.erase(it);
  }
  sk_sp<SkImage> img =
      acl_gpu_import_frame(gpu, f.fd, f.width, f.height, f.stride, f.offset,
                           f.drm_format, f.modifier, frame->buf, alpha);
  if (img) {
    textures.push_back({frame, st.st_ino, img});
    return img;
  }
  static bool said = false;
  if (!std::exchange(said, true))
    std::fprintf(stderr,
                 "acl-graphics: a hardware Bitmap (format 0x%x, modifier "
                 "0x%llx) was not imported on the GPU; its pixels are copied\n",
                 f.drm_format, static_cast<unsigned long long>(f.modifier));
  return st_frame_raster(f, alpha);
}

void draw_frame_immediate(SkCanvas* c,
                          const std::shared_ptr<AclFrame>& frame,
                          const SkRect& src,
                          const SkRect& dst,
                          const SkSamplingOptions& sampling,
                          const SkPaint* paint) {
  if (sk_sp<SkImage> img = frame_image(c, frame))
    c->drawImageRect(img.get(), src, dst, sampling, paint,
                     SkCanvas::kStrict_SrcRectConstraint);
}

// Its texture is made when the picture is replayed, on the present thread.
class AclFrameDrawable : public SkDrawable {
 public:
  AclFrameDrawable(std::shared_ptr<AclFrame> frame,
                   const SkRect& src,
                   const SkRect& dst,
                   const SkSamplingOptions& sampling,
                   const SkPaint* paint)
      : frame_(std::move(frame)), src_(src), dst_(dst), sampling_(sampling) {
    if (paint != nullptr)
      paint_ = *paint;
  }

 protected:
  SkRect onGetBounds() override { return dst_; }
  void onDraw(SkCanvas* c) override {
    draw_frame_immediate(c, frame_, src_, dst_, sampling_, &paint_);
  }

 private:
  std::shared_ptr<AclFrame> frame_;
  SkRect src_, dst_;
  SkSamplingOptions sampling_;
  SkPaint paint_;
};

void draw_frame(SkCanvas* c,
                const std::shared_ptr<AclFrame>& frame,
                const SkRect& src,
                const SkRect& dst,
                const SkSamplingOptions& sampling,
                const SkPaint* paint) {
  if (is_recording_canvas(c))
    c->drawDrawable(
        sk_make_sp<AclFrameDrawable>(frame, src, dst, sampling, paint).get());
  else
    draw_frame_immediate(c, frame, src, dst, sampling, paint);
}

bool read_frame(const AclFrame& frame, const SkPixmap& dst) {
  const AclStFrame& f = frame.buf->f;
  const sk_sp<SkImage> img = st_frame_raster(f, frame_has_alpha(f.drm_format));
  return img && img->readPixels(nullptr, dst, 0, 0);
}

// Draw a texture layer's latest frame at the canvas origin, scaled to the
// layer's WxH (the canvas is already positioned + clipped at the TextureView by
// the enclosing View.draw). Null frame -> nothing.
void draw_texture_layer_immediate(SkCanvas* c, AclTextureLayer* l) {
  static const bool walk_dbg = std::getenv("ACL_WALK_DEBUG") != nullptr;
  static std::atomic<int> ldbg{60};
  const bool dbg = walk_dbg && ldbg.fetch_sub(1, std::memory_order_relaxed) > 0;
  if (c == nullptr || l == nullptr || l->st == nullptr) {
    if (dbg)
      std::fprintf(stderr, "[acl.walk] layer draw SKIP c=%p l=%p st=%p\n",
                   static_cast<void*>(c), static_cast<void*>(l),
                   static_cast<void*>(l ? l->st : nullptr));
    return;
  }
  sk_sp<SkImage> img = l->st->snapshot();
  SkRect src = SkRect::MakeEmpty();
  if (img) {
    src = SkRect::MakeWH(static_cast<float>(img->width()),
                         static_cast<float>(img->height()));
  } else if (std::shared_ptr<AclStBuffer> buf = l->st->snapshot_buf()) {
    img = st_frame_image(c, l->st, buf, &src);
  }
  if (dbg)
    std::fprintf(stderr, "[acl.walk] layer draw l=%p wh=%dx%d img=%p %dx%d\n",
                 static_cast<void*>(l), l->width, l->height,
                 static_cast<void*>(img.get()), img ? img->width() : 0,
                 img ? img->height() : 0);
  if (!img) {
    g_tl_blanks.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  g_tl_frames.fetch_add(1, std::memory_order_relaxed);
  const float w = l->width > 0 ? static_cast<float>(l->width) : src.width();
  const float h = l->height > 0 ? static_cast<float>(l->height) : src.height();
  SkPaint p;
  p.setAlphaf(l->alpha);
  c->drawImageRect(img.get(), src, SkRect::MakeWH(w, h),
                   SkSamplingOptions(SkFilterMode::kLinear),
                   l->alpha < 1.0f ? &p : nullptr,
                   SkCanvas::kFast_SrcRectConstraint);
}

// Resolve-at-replay drawable: reads the layer's CURRENT frame at replay time,
// so a producing TextureView shows its latest content (mirrors
// AclRenderNodeDrawable). Holds a ref on the layer so it can't be freed by a
// Java-side decStrong between record and replay.
class AclTextureLayerDrawable : public SkDrawable {
 public:
  AclTextureLayerDrawable(AclTextureLayer* l, SkRect bounds)
      : layer_(l), bounds_(bounds) {
    if (layer_ != nullptr)
      layer_->incStrong(this);
  }
  ~AclTextureLayerDrawable() override {
    if (layer_ != nullptr)
      layer_->decStrong(this);
  }

 protected:
  SkRect onGetBounds() override { return bounds_; }
  void onDraw(SkCanvas* c) override { draw_texture_layer_immediate(c, layer_); }

 private:
  AclTextureLayer* layer_;
  SkRect bounds_;
};

// Draw a texture layer onto `c`: deferred (resolve-at-replay) onto a recording
// canvas, immediate onto the GPU/present canvas — same discipline as
// draw_rendernode.
void draw_texture_layer(SkCanvas* c, jlong layer) {
  auto* l = tlayer(layer);
  if (c == nullptr || l == nullptr)
    return;
  const SkRect bounds =
      SkRect::MakeWH(l->width > 0 ? static_cast<float>(l->width) : 1.0f,
                     l->height > 0 ? static_cast<float>(l->height) : 1.0f);
  if (is_recording_canvas(c)) {
    auto d = sk_make_sp<AclTextureLayerDrawable>(l, bounds);
    c->drawDrawable(d.get());
  } else {
    draw_texture_layer_immediate(c, l);
  }
}

// ── Producer feed: the runtime routes an app's GLThread-rendered TextureView
// frame here ────────── A SurfaceTexture's producer
// (eglCreateWindowSurfaceTexture -> an offscreen GL window) hands each rendered
// frame's pixels to acl-side, which calls this with the AclSurfaceTexture
// handle (read from SurfaceTexture.mSurfaceTexture). Software path: a
// CPU-copied raster SkImage (immutable, built on the producer thread) latched
// as `current`, so the TextureLayer drawable draws it at the next present.
// `rgba` is tightly packed, top-down RGBA_8888. Called from a4l runtime via
// dlsym.
extern "C" void acl_graphics_surfacetexture_set_pixels(jlong st_handle,
                                                       const void* rgba,
                                                       int w,
                                                       int h,
                                                       int stride) {
  auto* st = reinterpret_cast<AclSurfaceTexture*>(st_handle);
  if (st == nullptr || rgba == nullptr || w <= 0 || h <= 0)
    return;
  const SkImageInfo info =
      SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
  const SkPixmap pm(
      info, rgba,
      stride > 0 ? static_cast<size_t>(stride) : info.minRowBytes());
  sk_sp<SkImage> img = SkImage::MakeRasterCopy(pm);
  if (!img)
    return;
  std::shared_ptr<AclStBuffer> old;  // let go of outside the locks
  jobject weak = nullptr;
  JNIEnv* env = st_post_env();
  {
    // A SurfaceTexture finalized while its producer still swaps is not
    // touched.
    std::lock_guard<std::mutex> live(g_st_live_mu);
    if (g_st_live.count(st) == 0)
      return;
    std::lock_guard<std::mutex> lk(st->mu);
    st->current = std::move(img);
    old = std::move(st->current_buf);
    // The weak reference goes with nativeFinalize; post through a ref of
    // this thread's own, once the locks are let go.
    if (env != nullptr && st->weak_self != nullptr)
      weak = env->NewGlobalRef(st->weak_self);
  }  // present reads via snapshot()
  g_st_produced.fetch_add(
      1, std::memory_order_relaxed);  // signal the present loop to re-record
  bump_scene();  // a TextureView produced a new frame -> the scene changed
  // -> TextureView.invalidate() -> re-record so the drawable re-snapshots
  post_frame_available(env, weak);
}
// Bitmap.wrapHardwareBuffer for a4l: a Bitmap of `f`, which is not copied.
// `release(release_ctx)` is called exactly once, when the Bitmap and what was
// drawn of it are gone, or at once on failure (null). Called via dlsym.
extern "C" jobject acl_graphics_wrap_frame(JNIEnv* env,
                                           const AclStFrame* f,
                                           void (*release)(void*),
                                           void* release_ctx) {
  auto buf = std::make_shared<AclStBuffer>();
  buf->release = release;
  buf->release_ctx = release_ctx;
  if (f == nullptr || f->fd < 0 || f->width == 0 || f->height == 0)
    return nullptr;
  buf->f = *f;
  buf->f.fd = ::fcntl(f->fd, F_DUPFD_CLOEXEC, 0);
  if (buf->f.fd < 0)
    return nullptr;
  auto* w = new AclBitmap();
  const int width = static_cast<int>(f->width);
  const int height = static_cast<int>(f->height);
  w->bitmap.setInfo(SkImageInfo::Make(width, height, kN32_SkColorType,
                                      frame_has_alpha(f->drm_format)
                                          ? kPremul_SkAlphaType
                                          : kOpaque_SkAlphaType,
                                      SkColorSpace::MakeSRGB()));
  w->immutable = true;
  w->frame = std::make_shared<AclFrame>();
  w->frame->buf = std::move(buf);
  jvalue args[7]{};
  args[0].j = reinterpret_cast<jlong>(w);
  args[1].i = width;
  args[2].i = height;
  args[4].z = JNI_TRUE;  // premultiplied; no density, nine-patch or insets
  jobject bitmap = env->NewObjectA(g_bitmap_class, g_bitmap_ctor, args);
  if (bitmap == nullptr)
    delete w;
  return bitmap;
}
// HardwareRenderer.createHardwareBitmap: what a RenderNode draws, as a Bitmap.
// Bitmap.createBitmap(Picture) makes its Bitmap this way, unless it is given
// another config than HARDWARE.
// Drawn here in memory, and not by a render thread: as with
// Bitmap.copy(HARDWARE), the Bitmap is immutable and says it is ARGB_8888.
// Null, as on Android, for a size that cannot be had.
jobject HardwareRenderer_nCreateHardwareBitmap(JNIEnv* env,
                                               jclass,
                                               jlong node,
                                               jint width,
                                               jint height) {
  if (node == 0 || width <= 0 || height <= 0)
    return nullptr;
  auto w = std::make_unique<AclBitmap>();
  if (!w->bitmap.tryAllocPixels(
          SkImageInfo::Make(width, height, kN32_SkColorType,
                            kPremul_SkAlphaType, SkColorSpace::MakeSRGB())))
    return nullptr;
  w->bitmap.eraseColor(SK_ColorTRANSPARENT);
  SkCanvas canvas(w->bitmap);
  draw_rendernode_immediate(&canvas, rnode(node));
  w->bitmap.setImmutable();
  w->immutable = true;
  jvalue args[7]{};
  args[0].j = reinterpret_cast<jlong>(w.get());
  args[1].i = width;
  args[2].i = height;
  args[4].z = JNI_TRUE;  // premultiplied; no density, nine-patch or insets
  jobject bitmap = env->NewObjectA(g_bitmap_class, g_bitmap_ctor, args);
  if (bitmap != nullptr)
    w.release();  // the Bitmap's now
  return bitmap;
}
void st_deliver(jlong st_id, std::shared_ptr<AclStBuffer> buf, jlong ts);
// A decoder's frame for a SurfaceTexture (a MediaCodec configured with
// new Surface(SurfaceTexture)): an XBGR8888 dma-buf, already cropped to the
// picture, top row first. It is pending until the consumer latches it
// (TextureView's layer update, or the app's updateTexImage), then drawn from
// its dma-buf or bound to the app's external texture. `release(release_ctx)` is
// called exactly once, when graphics_jni lets go of the frame, whether it
// was taken or not. `st_id` (acl_graphics_surfacetexture_id) may name a
// SurfaceTexture already finalized; the frame is then dropped. Called from
// a4l runtime via dlsym, on the codec's timed-release thread.
extern "C" void acl_graphics_surfacetexture_set_frame(jlong st_id,
                                                      const AclStFrame* f,
                                                      jlong ts,
                                                      void (*release)(void*),
                                                      void* release_ctx) {
  auto buf = std::make_shared<AclStBuffer>();
  buf->release = release;
  buf->release_ctx = release_ctx;
  if (f == nullptr || f->fd < 0 || f->width == 0 || f->height == 0)
    return;
  buf->f = *f;
  buf->f.fd = ::fcntl(f->fd, F_DUPFD_CLOEXEC, 0);
  if (buf->f.fd < 0)
    return;
  st_deliver(st_id, std::move(buf), ts);
}
// A decoder's frame as it is, for a SurfaceTexture an app samples in its own
// GL (acl_graphics_surfacetexture_wants_yuv): delivered like set_frame's, and
// bound by updateTexImage; getTransformMatrix returns the frame's
// `transform`. `release(release_ctx)` is called exactly once.
extern "C" void acl_graphics_surfacetexture_set_yuv_frame(
    jlong st_id,
    const AclStYuvFrame* f,
    jlong ts,
    void (*release)(void*),
    void* release_ctx) {
  auto buf = std::make_shared<AclStBuffer>();
  buf->release = release;
  buf->release_ctx = release_ctx;
  if (f == nullptr || f->fd[0] < 0 || f->width == 0 || f->height == 0 ||
      f->plane_count == 0 || f->plane_count > 4)
    return;
  buf->yuv = true;
  buf->y = *f;
  for (int& fd : buf->y.fd)
    fd = -1;
  for (uint32_t i = 0; i < f->plane_count; ++i) {
    if (f->fd[i] < 0)
      continue;
    buf->y.fd[i] = ::fcntl(f->fd[i], F_DUPFD_CLOEXEC, 0);
    if (buf->y.fd[i] < 0)
      return;
  }
  st_deliver(st_id, std::move(buf), ts);
}
// Whether a SurfaceTexture takes a decoder's frame as it is: while an app's
// GL context holds it, unless that GL has refused one, and otherwise (a
// TextureView, or no consumer yet) while the present device draws YUV,
// unless it has refused one. a4l asks per frame.
extern "C" bool acl_graphics_surfacetexture_wants_yuv(jlong st_id) {
  std::lock_guard<std::mutex> live(g_st_live_mu);
  AclSurfaceTexture* st = st_by_id(st_id);
  if (st == nullptr)
    return false;
  std::lock_guard<std::mutex> lk(st->mu);
  if (st->released)
    return false;
  if (!st->detached && st->tex_name > 0)  // an app's GL
    return g_st_gl_bind_yuv.load(std::memory_order_acquire) != nullptr &&
           !st->yuv_refused;
  // A TextureView, or nothing yet: the present device draws it.
  return acl_gpu_draws_yuv() && !st->yuv_draw_refused;
}
// The id a4l keeps for the SurfaceTexture `st_handle` (its
// SurfaceTexture.mSurfaceTexture), read while the Java object holds it, so
// the handle is live; 0 if it is not one. Frames are sent by this id: a
// handle can come back as a new SurfaceTexture's, an id cannot.
extern "C" jlong acl_graphics_surfacetexture_id(jlong st_handle) {
  std::lock_guard<std::mutex> live(g_st_live_mu);
  auto* st = reinterpret_cast<AclSurfaceTexture*>(st_handle);
  return g_st_live.count(st) != 0 ? static_cast<jlong>(st->id) : 0;
}
// The size a SurfaceTexture's frames are drawn at, where that is known and
// nothing else reads them: its default buffer size, which a TextureView sets
// to its own, while no app GL holds it (an app sampling it in its own GL
// gets the frames at their size, as on Android). False otherwise. A frame
// converted for it can be converted at this size: the TextureView draws it
// there anyway.
extern "C" bool acl_graphics_surfacetexture_draw_size(jlong st_id,
                                                      int* w,
                                                      int* h) {
  std::lock_guard<std::mutex> live(g_st_live_mu);
  AclSurfaceTexture* st = st_by_id(st_id);
  if (st == nullptr || w == nullptr || h == nullptr)
    return false;
  std::lock_guard<std::mutex> lk(st->mu);
  if (st->released || (!st->detached && st->tex_name > 0) || st->def_w <= 0 ||
      st->def_h <= 0)
    return false;
  *w = st->def_w;
  *h = st->def_h;
  return true;
}
// wants_yuv for a frame of this format and layout: the same answer for an
// app's GL; for a TextureView, no where the present device does not sample
// the layout, which wants_yuv learns only from a refused frame (and that
// frame is not shown). a4l asks per frame, where this library has it.
extern "C" bool acl_graphics_surfacetexture_wants_frame(jlong st_id,
                                                        uint32_t drm_format,
                                                        uint64_t modifier,
                                                        uint32_t plane_count) {
  std::lock_guard<std::mutex> live(g_st_live_mu);
  AclSurfaceTexture* st = st_by_id(st_id);
  if (st == nullptr)
    return false;
  std::lock_guard<std::mutex> lk(st->mu);
  if (st->released)
    return false;
  if (!st->detached && st->tex_name > 0)  // an app's GL
    return g_st_gl_bind_yuv.load(std::memory_order_acquire) != nullptr &&
           !st->yuv_refused;
  return !st->yuv_draw_refused &&
         acl_gpu_takes_yuv(drm_format, modifier, plane_count);
}
// a4l's EGL hook for binding a decoder's frame as it is.
extern "C" void acl_graphics_set_st_gl_yuv_hook(StGlBindYuvFn bind) {
  g_st_gl_bind_yuv.store(bind, std::memory_order_release);
}
// Make `buf` the SurfaceTexture's pending frame and tell its listener.
void st_deliver(jlong st_id, std::shared_ptr<AclStBuffer> buf, jlong ts) {
  std::shared_ptr<AclStBuffer> old;  // let go of outside the locks
  jobject weak = nullptr;
  JNIEnv* env = st_post_env();
  {
    std::lock_guard<std::mutex> live(g_st_live_mu);
    AclSurfaceTexture* st = st_by_id(st_id);
    if (st == nullptr)
      return;
    std::lock_guard<std::mutex> lk(st->mu);
    if (st->released)
      return;
    old = std::move(st->pending_buf);
    st->pending_buf = std::move(buf);
    st->pending = nullptr;
    st->pending_ts = ts;
    // The weak reference goes with nativeFinalize; post through a ref of
    // this thread's own, once the locks are let go.
    if (env != nullptr && st->weak_self != nullptr)
      weak = env->NewGlobalRef(st->weak_self);
  }
  g_st_produced.fetch_add(1, std::memory_order_relaxed);
  bump_scene();
  post_frame_available(env, weak);
}
// a4l's EGL hooks for binding a decoder frame to an app's external texture
// (updateTexImage). Called once by a4l runtime after loading this library.
extern "C" void acl_graphics_set_st_gl_hooks(StGlBindFn bind,
                                             StGlUnbindFn unbind) {
  g_st_gl_unbind.store(unbind, std::memory_order_release);
  g_st_gl_bind.store(bind, std::memory_order_release);
}
// A monotonically increasing count of produced SurfaceTexture frames. The
// present loop force-records the frame after any TextureView produced, so
// cached ANCESTOR pictures re-snapshot the resolve-at- replay layer drawable
// (SkPicture snapshots drawables, so a cached ancestor otherwise holds a stale
// frame). Self-limiting: only while a TextureView animates. Read via dlsym by
// the runtime.
extern "C" std::uint64_t acl_graphics_surfacetexture_produced() {
  return g_st_produced.load(std::memory_order_relaxed);
}
// The SurfaceTexture's default buffer size (TextureView set it to the view's
// WxH before the app's GLThread created the producer surface), so a4l can size
// the offscreen GL window to match — no aspect distortion. false if unset.
// Called from a4l runtime via dlsym.
extern "C" bool acl_graphics_surfacetexture_default_size(jlong st_handle,
                                                         int* w,
                                                         int* h) {
  auto* st = reinterpret_cast<AclSurfaceTexture*>(st_handle);
  if (st == nullptr)
    return false;
  std::lock_guard<std::mutex> lk(st->mu);
  if (st->def_w <= 0 || st->def_h <= 0)
    return false;
  if (w != nullptr)
    *w = st->def_w;
  if (h != nullptr)
    *h = st->def_h;
  return true;
}

// android.graphics.SurfaceTexture natives (instance methods; regular JNI, none
// @CriticalNative).
void SurfaceTexture_nativeInit(JNIEnv* env,
                               jobject thiz,
                               jboolean isDetached,
                               jint texName,
                               jboolean /*singleBuffer*/,
                               jobject weakSelf) {
  auto* st = new AclSurfaceTexture();
  st->detached = (isDetached == JNI_TRUE);
  st->tex_name = texName;
  st->weak_self = weakSelf != nullptr ? env->NewGlobalRef(weakSelf) : nullptr;
  if (g_st_field != nullptr)
    env->SetLongField(thiz, g_st_field, reinterpret_cast<jlong>(st));
  {
    std::lock_guard<std::mutex> live(g_st_live_mu);
    st->id = ++g_st_next_id;
    g_st_live.insert(st);
    g_st_by_id[st->id] = st;
  }
  if (g_st_post == nullptr) {  // cache the frame-available notify seam once
    env->GetJavaVM(&g_st_vm);
    jclass c = env->GetObjectClass(thiz);
    g_st_class = static_cast<jclass>(env->NewGlobalRef(c));
    g_st_post = env->GetStaticMethodID(c, "postEventFromNative",
                                       "(Ljava/lang/ref/WeakReference;)V");
    env->DeleteLocalRef(c);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
  g_st_created.fetch_add(1, std::memory_order_relaxed);
}
void SurfaceTexture_nativeFinalize(JNIEnv* env, jobject thiz) {
  auto* st = st_from(env, thiz);
  if (st == nullptr)
    return;
  {
    std::lock_guard<std::mutex> live(g_st_live_mu);
    g_st_live.erase(st);
    g_st_by_id.erase(st->id);
  }  // no frame is sent to it from here on
  st_gl_drop(st);
  if (st->weak_self != nullptr)
    env->DeleteGlobalRef(st->weak_self);
  delete st;
  if (g_st_field != nullptr)
    env->SetLongField(thiz, g_st_field, 0);
}
void SurfaceTexture_nativeGetTransformMatrix(JNIEnv* env,
                                             jobject thiz,
                                             jfloatArray mtx) {
  // Column-major 4x4s that apps multiply into their texture coordinates. A
  // decoder frame is bound to the app's external texture top row first, so
  // the matrix holds Android's Y flip: texture coordinate (0, 0), the bottom
  // left in GL, samples the picture's bottom left. A converted frame is
  // already cropped; a frame as it is carries its own matrix, which crops it
  // too. A produced image (a GL producer's readback) is drawn by a4l's
  // TextureView layer, not sampled by the app, and keeps the identity.
  static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0,
                                  0, 0, 1, 0, 0, 0, 0, 1};
  static const float flip[16] = {1, 0, 0, 0, 0, -1, 0, 0,
                                 0, 0, 1, 0, 0, 1,  0, 1};
  auto* st = st_from(env, thiz);
  const std::shared_ptr<AclStBuffer> buf =
      st != nullptr ? st->snapshot_buf() : nullptr;
  // A frame as it is carries its own: the flip, and its crop.
  const float* m = buf == nullptr ? ident : buf->yuv ? buf->y.transform : flip;
  if (mtx != nullptr && env->GetArrayLength(mtx) >= 16)
    env->SetFloatArrayRegion(mtx, 0, 16, m);
}
jlong SurfaceTexture_nativeGetTimestamp(JNIEnv* env, jobject thiz) {
  auto* st = st_from(env, thiz);
  return st != nullptr ? st->timestamp : 0;
}
jint SurfaceTexture_nativeGetDataSpace(JNIEnv*, jobject) {
  return 0;
}  // DataSpace.DATASPACE_UNKNOWN
void SurfaceTexture_nativeSetDefaultBufferSize(JNIEnv* env,
                                               jobject thiz,
                                               jint w,
                                               jint h) {
  auto* st = st_from(env, thiz);
  if (st != nullptr) {
    std::lock_guard<std::mutex> lk(st->mu);
    st->def_w = w;
    st->def_h = h;
  }
}
void SurfaceTexture_nativeUpdateTexImage(JNIEnv* env, jobject thiz) {
  auto* st = st_from(env, thiz);
  if (st == nullptr)
    return;
  st->latch();
  st_gl_bind_current(st);  // the app's own GL, when it is attached to one
}
void SurfaceTexture_nativeReleaseTexImage(JNIEnv*, jobject) {}
jint SurfaceTexture_nativeDetachFromGLContext(JNIEnv* env, jobject thiz) {
  auto* st = st_from(env, thiz);
  if (st != nullptr) {
    {
      std::lock_guard<std::mutex> lk(st->mu);
      st->detached = true;
    }
    st_gl_drop(st);
  }
  return 0;  // NO_ERROR
}
jint SurfaceTexture_nativeAttachToGLContext(JNIEnv* env,
                                            jobject thiz,
                                            jint texName) {
  auto* st = st_from(env, thiz);
  if (st != nullptr) {
    {
      std::lock_guard<std::mutex> lk(st->mu);
      st->detached = false;
      st->tex_name = texName;
    }
    // The new context's texture shows the latched frame at once, as on
    // Android.
    st_gl_bind_current(st);
  }
  return 0;
}
void SurfaceTexture_nativeRelease(JNIEnv* env, jobject thiz) {
  auto* st = st_from(env, thiz);
  if (st == nullptr)
    return;
  st_gl_drop(st);
  std::shared_ptr<AclStBuffer> pending_buf, current_buf;  // let go of after
  std::lock_guard<std::mutex> lk(st->mu);
  st->released = true;
  st->pending = nullptr;
  st->current = nullptr;
  pending_buf = std::move(st->pending_buf);
  current_buf = std::move(st->current_buf);
}
jboolean SurfaceTexture_nativeIsReleased(JNIEnv* env, jobject thiz) {
  auto* st = st_from(env, thiz);
  return (st != nullptr && st->released) ? JNI_TRUE : JNI_FALSE;
}

// android.graphics.TextureLayer natives (static; layerUpdater is the
// AclTextureLayer handle).
jboolean TextureLayer_nPrepare(JNIEnv*,
                               jclass,
                               jlong layer,
                               jint w,
                               jint h,
                               jboolean /*opaque*/) {
  auto* l = tlayer(layer);
  if (l != nullptr) {
    l->width = w;
    l->height = h;
  }
  return JNI_TRUE;  // "layer changed" — cheap; a4l re-records the layer draw
                    // every frame anyway
}
void TextureLayer_nSetLayerPaint(JNIEnv*, jclass, jlong layer, jlong paint) {
  auto* l = tlayer(layer);
  if (l == nullptr)
    return;
  auto* ap = reinterpret_cast<AclPaint*>(paint);
  l->alpha = ap != nullptr ? ap->paint.getAlphaf() : 1.0f;
}
void TextureLayer_nSetTransform(JNIEnv*, jclass, jlong, jlong) {
}  // TextureView.setTransform: staged
void TextureLayer_nSetSurfaceTexture(JNIEnv* env,
                                     jclass,
                                     jlong layer,
                                     jobject stObj) {
  auto* l = tlayer(layer);
  if (l != nullptr)
    l->st = stObj != nullptr ? st_from(env, stObj) : nullptr;
}
void TextureLayer_nUpdateSurfaceTexture(JNIEnv*, jclass, jlong layer) {
  auto* l = tlayer(layer);
  if (l != nullptr && l->st != nullptr)
    l->st->latch();
}

// android.graphics.HardwareRenderer layer natives (static; nativeProxy ignored
// — a4l has no RT proxy).
jlong HardwareRenderer_nCreateTextureLayer(JNIEnv*, jclass, jlong /*proxy*/) {
  return reinterpret_cast<jlong>(
      new AclTextureLayer());  // TextureLayer.<init> incStrongs via
                               // VirtualRefBasePtr
}
void HardwareRenderer_nBuildLayer(JNIEnv*, jclass, jlong, jlong) {}
jboolean HardwareRenderer_nCopyLayerInto(JNIEnv*, jclass, jlong, jlong, jlong) {
  return JNI_FALSE;
}
void HardwareRenderer_nPushLayerUpdate(JNIEnv*, jclass, jlong, jlong layer) {
  auto* l = tlayer(layer);
  if (l != nullptr && l->st != nullptr)
    l->st->latch();
}
void HardwareRenderer_nCancelLayerUpdate(JNIEnv*, jclass, jlong, jlong) {}
void HardwareRenderer_nDetachSurfaceTexture(JNIEnv*,
                                            jclass,
                                            jlong,
                                            jlong layer) {
  auto* l = tlayer(layer);
  if (l != nullptr)
    l->st = nullptr;
}

// android.view.TextureView natives — the producer side of a TextureView's own
// SurfaceTexture. The "native window" is the producer end of the SAME stream
// (Surface(SurfaceTexture) / GL / lockCanvas feed frames in), so mNativeWindow
// just references the AclSurfaceTexture (NOT owned — the SurfaceTexture owns it
// via mSurfaceTexture/nativeFinalize). Stored so getTextureLayer completes and
// TextureView.lockCanvas can find the stream (the software producer is Stage 2
// — nLockCanvas is a truthful "can't lock yet" for now, so lockCanvas() returns
// null rather than crashing the traversal).
jfieldID g_tv_window_field = nullptr;  // TextureView.mNativeWindow (long)
void TextureView_nCreateNativeWindow(JNIEnv* env, jobject thiz, jobject stObj) {
  AclSurfaceTexture* st = stObj != nullptr ? st_from(env, stObj) : nullptr;
  if (g_tv_window_field != nullptr)
    env->SetLongField(thiz, g_tv_window_field, reinterpret_cast<jlong>(st));
}
void TextureView_nDestroyNativeWindow(JNIEnv* env, jobject thiz) {
  if (g_tv_window_field != nullptr)
    env->SetLongField(thiz, g_tv_window_field, 0);
}
jboolean TextureView_nLockCanvas(JNIEnv*, jclass, jlong, jobject, jobject) {
  return JNI_FALSE;
}
void TextureView_nUnlockCanvasAndPost(JNIEnv*, jclass, jlong, jobject) {}

// NOTE: every RecordingCanvas native is @CriticalNative — the JVM calls it with
// the raw C ABI and passes ONLY the declared Java args (NO JNIEnv*, NO jclass).
// These signatures must therefore start at the first Java parameter, or the
// args land two registers off. (BaseRecordingCanvas natives are
// @FastNative, which keeps the normal env/jclass convention — hence kBaseCanvas
// is reused for them.)

// RecordingCanvas.nCreateDisplayListCanvas(node, w, h): the present-root node
// returns the GPU SkCanvas (immediate); any other node gets a fresh
// SkPictureRecorder (records into a picture).
jlong RecordingCanvas_nCreate(jlong node, jint w, jint h) {
  auto* n = reinterpret_cast<AclRenderNode*>(node);
  if (n != nullptr && n->is_present_root) {
    // Deferred present: record into a picture (replayed at gpu_end). The
    // recorder is created once and its canvas ptr is stable across
    // begin/finish; nTraverse drives begin/finish each frame.
    if (g_present_defer.load(std::memory_order_relaxed)) {
      // ACL_PRESENT_WALK: record the present-root into a NodeRecorder (like
      // every other node) so the replay can walk it directly on the GPU canvas
      // (functors draw in z-order). The handle is stable across begin/finish
      // (begin_record reset()s it); finish_record snapshots its display list.
      if (present_walk()) {
        if (g_present_root_rec == 0) {
          g_present_root_rec =
              reinterpret_cast<jlong>(new NodeRecorder(w, h)) | kRecorderTag;
          g_present_root_node = n;
        }
        return g_present_root_rec;
      }
      if (g_present_recorder == nullptr) {
        g_present_recorder = new SkPictureRecorder();
        g_present_record_canvas = g_present_recorder->beginRecording(
            SkRect::MakeIWH(w > 0 ? w : 1, h > 0 ? h : 1));
        std::lock_guard<std::mutex> lk(g_rec_mu);
        g_recorders[g_present_record_canvas] = g_present_recorder;
      }
      return reinterpret_cast<jlong>(g_present_record_canvas);
    }
    if (g_present_gpu_canvas != 0)
      return g_present_gpu_canvas;
  }
  g_rn_begins.fetch_add(1, std::memory_order_relaxed);
  // A NodeRecorder: records segmented content (own ops + live child/layer
  // boundaries). Its handle is tagged so canvas_sk() resolves it to the current
  // segment; stable across the boundary splits.
  auto* nr = new NodeRecorder(w, h);
  return reinterpret_cast<jlong>(nr) | kRecorderTag;
}
// nResetDisplayListCanvas(canvas, node, w, h): re-begin recording (clears the
// prior display list).
void RecordingCanvas_nReset(jlong canvas, jlong /*node*/, jint w, jint h) {
  if (is_recorder_handle(canvas)) {
    recorder_of(canvas)->reset(w, h);
    return;
  }
  if (canvas == g_present_gpu_canvas)
    return;  // root draws immediate; nothing to reset
  auto* c = canvas_sk(
      canvas);  // deferred present-root record canvas (g_present_record_canvas)
  std::lock_guard<std::mutex> lk(g_rec_mu);
  auto it = g_recorders.find(c);
  if (it != g_recorders.end())
    it->second->beginRecording(SkRect::MakeIWH(w > 0 ? w : 1, h > 0 ? h : 1));
}
// nFinishRecording(canvas, node): finalize the recording into the node's
// display list.
void RecordingCanvas_nFinish(jlong canvas, jlong node) {
  g_rn_finishes.fetch_add(1, std::memory_order_relaxed);
  auto* n = reinterpret_cast<AclRenderNode*>(node);
  if (is_recorder_handle(canvas)) {
    std::vector<DisplayItem> items = recorder_of(canvas)->finish();
    if (n != nullptr) {
      n->set_content(std::move(items), nullptr);
      n->force_epoch = g_frame_epoch.load(
          std::memory_order_relaxed);  // recorded this frame -> now valid
      gate_check_note_recorded(*n);
    }
    bump_scene();  // a node re-recorded its content -> the frame changed
    return;
  }
  if (canvas == g_present_gpu_canvas)
    return;  // root: content already drawn immediate
  auto* c = canvas_sk(canvas);
  std::lock_guard<std::mutex> lk(g_rec_mu);
  auto it = g_recorders.find(c);
  if (it != g_recorders.end() && n != nullptr)
    n->set_content(n->content()->items, it->second->finishRecordingAsPicture());
}
// nDrawRenderNode(canvas, node): record a live child boundary into the
// recording, or (on the present- root GPU/deferred canvas) replay the node —
// draw_rendernode walks it live / defers it.
void RecordingCanvas_nDrawRenderNode(jlong canvas, jlong node) {
  g_rn_replays.fetch_add(1, std::memory_order_relaxed);
  tick_draw();
  if (is_recorder_handle(canvas)) {
    recorder_of(canvas)->boundary_child(reinterpret_cast<AclRenderNode*>(node));
    return;
  }
  draw_rendernode(canvas_sk(canvas), reinterpret_cast<AclRenderNode*>(node));
}
// RecordingCanvas.enableZ(true)/disableZ(false): the framework brackets a
// ViewGroup's children with this so hwui draws them in Z order and casts
// elevation shadows. Mark the recorder so child boundaries recorded in the
// region are Z-ordered by the walk.
void RecordingCanvas_nEnableZ(jlong canvas, jboolean enable) {
  if (is_recorder_handle(canvas))
    recorder_of(canvas)->z_enabled = (enable == JNI_TRUE);
}
// RecordingCanvas.drawTextureLayer(layer): composite a TextureView's
// SurfaceTexture frame into the display list (@CriticalNative — canvas, layer
// only). Draws the layer's latest frame, or nothing until a producer feeds one
// (Stage 2) — either way the traversal completes.
void RecordingCanvas_nDrawTextureLayer(jlong canvas, jlong layer) {
  tick_draw();
  if (is_recorder_handle(canvas)) {
    recorder_of(canvas)->boundary_layer(tlayer(layer));
    return;
  }
  draw_texture_layer(canvas_sk(canvas), layer);
}
jint RecordingCanvas_nGetMaximumTextureWidth() {
  return 8192;
}
jint RecordingCanvas_nGetMaximumTextureHeight() {
  return 8192;
}
// RecordingCanvas' hardware-only draws take animatable CanvasProperty handles
// (ripple/reveal) or a WebView functor — a4l has no display-list animator, so
// these are no-op stubs (no crash; the static content still renders through the
// BaseRecordingCanvas.nDraw* path). All @CriticalNative.
void RecordingCanvas_nDrawCircleProp(jlong, jlong, jlong, jlong, jlong) {}
void RecordingCanvas_nDrawRoundRectProp(jlong,
                                        jlong,
                                        jlong,
                                        jlong,
                                        jlong,
                                        jlong,
                                        jlong,
                                        jlong) {}
void RecordingCanvas_nDrawRipple(jlong,
                                 jlong,
                                 jlong,
                                 jlong,
                                 jlong,
                                 jlong,
                                 jlong,
                                 jint,
                                 jlong) {}
// The WebView hardware draw: RecordingCanvas.drawWebViewFunctor(functor) lands
// here on a4l's present- root canvas. Route the functor into a4l's
// Ganesh-Vulkan present via the AwDrawFn Vulkan path (webview_functor.cpp):
// draw an SkDrawable whose Skia GPU flush hands Chromium the frame's secondary
// command buffer to record into. No-op if the VK seam isn't wired (GL mode /
// hooks unset) — the WebView area is then left unpainted rather than crashing.
extern "C" void acl_graphics_present_record_functor(void* sk_canvas,
                                                    int functor);
void RecordingCanvas_nDrawWebViewFunctor(jlong canvas, jint functor) {
  // Default deferred present (ACL_PRESENT_WALK, the default — see
  // present_walk): record the functor as an in-order boundary (like
  // nDrawTextureLayer) so the replay's direct tree walk reaches it AT ITS
  // Z-POSITION on the DIRECT GPU canvas — the map renders AND native overlays
  // (toolbar, FAB) drawn after it compose ON TOP. This only works because
  // present_replay_onto walks the tree directly; a Vulkan AwDrawFn
  // secondary-command-buffer draw needs the direct present canvas + its on_sync
  // timing, which the legacy drawPicture replay (ACL_PRESENT_NOWALK) cannot
  // give — there the functor falls through to the draw-last path below (map
  // renders, overlays covered). See webview-renderthread-fix.
  const bool walk =
      present_walk() && g_present_defer.load(std::memory_order_relaxed);
  if (walk && is_recorder_handle(canvas)) {
    recorder_of(canvas)->boundary_functor(static_cast<int>(functor));
    return;
  }
  // Legacy (ACL_PRESENT_NOWALK, draw-last) + present-root immediate: resolve
  // the handle and draw straight onto the GPU canvas. `canvas` may be a
  // bit-tagged raster handle, so canvas_sk() before the functor helpers
  // dereference it (getDeviceClipBounds on a tagged pointer SIGSEGVs in
  // topDevice()).
  SkCanvas* sk = canvas_sk(canvas);
  if (sk == nullptr)
    return;
  if (g_present_defer.load(std::memory_order_relaxed))
    acl_graphics_present_record_functor(reinterpret_cast<void*>(sk),
                                        static_cast<int>(functor));
  else
    acl_graphics_draw_webview_functor(reinterpret_cast<void*>(sk),
                                      static_cast<int>(functor));
}
// nPunchHole: how a SurfaceView makes itself a window onto what lies below
// the app's surface. SurfaceView calls Canvas.punchHole() from its own draw,
// so the hole lands after everything its ancestors drew, their backgrounds
// included, and before whatever the app draws over the video. The rectangle
// (rounded by rx,ry) is written transparent with kSrc, so it replaces what is
// there instead of blending with it.
//
// A hole only shows something where the surface below has something to show:
// a4l's video plane, under an ARGB toplevel. Elsewhere it shows black, which
// is what Android shows before a SurfaceView's first frame.
//
// @FastNative on BaseRecordingCanvas -> keep env/jclass.
void BaseRecordingCanvas_nPunchHole(JNIEnv*,
                                    jclass,
                                    jlong canvas,
                                    jfloat l,
                                    jfloat t,
                                    jfloat r,
                                    jfloat b,
                                    jfloat rx,
                                    jfloat ry) {
  auto* c = canvas_sk(canvas);
  static int diag = 0;
  if (std::getenv("ACL_MC_DIAG") != nullptr && (diag++ % 60 == 0)) {
    SkIRect clip = SkIRect::MakeEmpty();
    SkMatrix m = SkMatrix::I();
    if (c != nullptr) {
      clip = c->getDeviceClipBounds();
      m = c->getTotalMatrix();
    }
    __android_log_print(
        4, "acl.punch",
        "punchHole #%d ltrb=(%.0f,%.0f,%.0f,%.0f) r=(%.0f,%.0f) "
        "canvas=%s recorder=%d t=(%.0f,%.0f) clip=(%d,%d,%d,%d)",
        diag, l, t, r, b, rx, ry, c != nullptr ? "ok" : "none",
        is_recorder_handle(canvas) ? 1 : 0, m.getTranslateX(),
        m.getTranslateY(), clip.fLeft, clip.fTop, clip.fRight, clip.fBottom);
  }
  if (c == nullptr || !(r > l) || !(b > t))
    return;
  tick_draw();
  SkPaint hole;
  hole.setBlendMode(SkBlendMode::kSrc);
  // ACL_PUNCH_DEBUG: translucent magenta, to see where holes land.
  hole.setColor(std::getenv("ACL_PUNCH_DEBUG") != nullptr
                    ? 0x80FF00FFu
                    : SK_ColorTRANSPARENT);
  const SkRect rect = SkRect::MakeLTRB(l, t, r, b);
  const bool round = rx > 0 && ry > 0;
  if (round) {
    hole.setAntiAlias(true);
    c->drawRoundRect(rect, rx, ry, hole);
  } else {
    c->drawRect(rect, hole);
  }
  // For a compositing layer over this node (draw_rendernode_immediate).
  if (is_recorder_handle(canvas)) {
    g_holes_punched.store(true, std::memory_order_relaxed);
    recorder_of(canvas)->note_hole(
        (round ? SkPath::RRect(rect, rx, ry) : SkPath::Rect(rect))
            .makeTransform(c->getTotalMatrix()));
  }
}

const JNINativeMethod kBaseRecordingExtra[] = {
    {"nPunchHole", "(JFFFFFF)V",
     reinterpret_cast<void*>(BaseRecordingCanvas_nPunchHole)},
};

// android.graphics.CanvasProperty — an animatable float/paint holder for
// RecordingCanvas' ripple/ reveal draws (RippleDrawable). a4l has no
// display-list animator (nDrawCircleProp is a no-op), so the value is never
// read; the handle only has to be a real VirtualLightRefBase because
// CanvasProperty wraps it in a VirtualRefBasePtr that inc/decStrongs it on
// finalize.
const JNINativeMethod kCanvasProperty[] = {
    {"nCreateFloat", "(F)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jfloat) -> jlong {
       return reinterpret_cast<jlong>(new VirtualLightRefBase());
     })},
    {"nCreatePaint", "(J)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) -> jlong {
       return reinterpret_cast<jlong>(new VirtualLightRefBase());
     })},
};

// android.graphics.animation.RenderNodeAnimator — the RenderThread-driven
// property animator behind Material ripples, circular reveals, and property
// (alpha/translation/scale) animations. a4l re-owns the render stack (hwui
// dropped), and there is no display-list animator on the RenderThread, so the
// animated value is never read: the paired CanvasProperty/RecordingCanvas draws
// (nDrawRipple/ nDrawCircleProp) are no-ops. Stub the whole seam so an app that
// starts one does not hit an UnsatisfiedLinkError mid-draw (which threw every
// frame and froze the screen on the transition — e.g. tapping a list item's
// ripple). The native ptr is wrapped in a VirtualRefBasePtr (inc/decStrong on
// finalize), so each creator returns a real ref-counted VirtualLightRefBase;
// control calls are no-ops. The animation never fires callOnFinished, so it
// stays "running" and draws nothing — harmless (a ripple/reveal simply shows
// its end state). nGetDuration returns the AOSP default.
const JNINativeMethod kRenderNodeAnimator[] = {
    {"nCreateAnimator", "(IF)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jint, jfloat) -> jlong {
       return reinterpret_cast<jlong>(new VirtualLightRefBase());
     })},
    {"nCreateCanvasPropertyFloatAnimator", "(JF)J",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jfloat) -> jlong {
       return reinterpret_cast<jlong>(new VirtualLightRefBase());
     })},
    {"nCreateCanvasPropertyPaintAnimator", "(JIF)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong, jint, jfloat) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nCreateRevealAnimator", "(IIFF)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jint, jint, jfloat, jfloat) -> jlong {
           return reinterpret_cast<jlong>(new VirtualLightRefBase());
         })},
    {"nSetStartValue", "(JF)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jfloat) {})},
    {"nSetDuration", "(JJ)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jlong) {})},
    {"nGetDuration", "(J)J",
     reinterpret_cast<void*>(
         +[](JNIEnv*, jclass, jlong) -> jlong { return 300; })},
    {"nSetStartDelay", "(JJ)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jlong) {})},
    {"nSetInterpolator", "(JJ)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jlong) {})},
    {"nSetAllowRunningAsync", "(JZ)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jboolean) {})},
    {"nSetListener", "(JLandroid/graphics/animation/RenderNodeAnimator;)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jobject) {})},
    {"nStart", "(J)V", reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) {})},
    {"nEnd", "(J)V", reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) {})},
};

// android.graphics.DashPathEffect -> SkDashPathEffect; the
// android.graphics.PathEffect base owns the native SkPathEffect* and frees it
// on finalize. Applied to a Paint by Paint.nSetPathEffect, so a dashed stroke
// (e.g. a grid separator) renders instead of throwing UnsatisfiedLinkError
// mid-draw.
jlong DashPathEffect_nativeCreate(JNIEnv* env,
                                  jclass,
                                  jfloatArray intervals,
                                  jfloat phase) {
  if (intervals == nullptr)
    return 0;
  const jsize count = env->GetArrayLength(intervals);
  if (count < 2 || (count & 1))
    return 0;  // Skia requires an even interval count >= 2
  std::vector<SkScalar> iv(static_cast<size_t>(count));
  env->GetFloatArrayRegion(intervals, 0, count, iv.data());
  sk_sp<SkPathEffect> e = SkDashPathEffect::Make(iv.data(), count, phase);
  return reinterpret_cast<jlong>(
      e.release());  // may be null (Java tolerates 0)
}
void PathEffect_nativeDestructor(JNIEnv*, jclass, jlong ptr) {
  SkSafeUnref(reinterpret_cast<SkPathEffect*>(ptr));
}
// android.graphics.CornerPathEffect -> SkCornerPathEffect (rounds path corners
// by `radius`). Telegram builds rounded UI shapes with it in
// LaunchActivity.onCreate; without it the native throws UnsatisfiedLinkError
// and onCreate fails. Same PathEffect base owns/frees the handle.
jlong CornerPathEffect_nativeCreate(JNIEnv*, jclass, jfloat radius) {
  sk_sp<SkPathEffect> e = SkCornerPathEffect::Make(radius);
  return reinterpret_cast<jlong>(
      e.release());  // may be null (radius<=0); Java tolerates 0
}

// android.graphics.Color HSV conversions. The host libandroid_runtime does not
// register the graphics JNI, so Color.HSVToColor/RGBToHSV (e.g. an app picking
// a random stroke color) throws UnsatisfiedLinkError mid-onTouchEvent — which
// propagates out of dispatchTouchEvent and looks like dropped input. Back them
// with Skia's SkHSVToColor / SkRGBToHSV.
jint Color_nativeHSVToColor(JNIEnv* env,
                            jclass,
                            jint alpha,
                            jfloatArray hsvArray) {
  if (hsvArray == nullptr || env->GetArrayLength(hsvArray) < 3)
    return 0;
  jfloat buf[3];
  env->GetFloatArrayRegion(hsvArray, 0, 3, buf);
  const SkScalar hsv[3] = {buf[0], buf[1], buf[2]};
  return static_cast<jint>(SkHSVToColor(static_cast<U8CPU>(alpha), hsv));
}
void Color_nativeRGBToHSV(JNIEnv* env,
                          jclass,
                          jint r,
                          jint g,
                          jint b,
                          jfloatArray hsvArray) {
  if (hsvArray == nullptr || env->GetArrayLength(hsvArray) < 3)
    return;
  SkScalar hsv[3];
  SkRGBToHSV(static_cast<U8CPU>(r), static_cast<U8CPU>(g),
             static_cast<U8CPU>(b), hsv);
  const jfloat buf[3] = {hsv[0], hsv[1], hsv[2]};
  env->SetFloatArrayRegion(hsvArray, 0, 3, buf);
}
const JNINativeMethod kColor[] = {
    {"nativeHSVToColor", "(I[F)I",
     reinterpret_cast<void*>(Color_nativeHSVToColor)},
    {"nativeRGBToHSV", "(III[F)V",
     reinterpret_cast<void*>(Color_nativeRGBToHSV)},
};
const JNINativeMethod kDashPathEffect[] = {
    {"nativeCreate", "([FF)J",
     reinterpret_cast<void*>(DashPathEffect_nativeCreate)},
};
const JNINativeMethod kCornerPathEffect[] = {
    {"nativeCreate", "(F)J",
     reinterpret_cast<void*>(CornerPathEffect_nativeCreate)},
};
const JNINativeMethod kPathEffect[] = {
    {"nativeDestructor", "(J)V",
     reinterpret_cast<void*>(PathEffect_nativeDestructor)},
};

const JNINativeMethod kRecordingCanvas[] = {
    {"nCreateDisplayListCanvas", "(JII)J",
     reinterpret_cast<void*>(RecordingCanvas_nCreate)},
    {"nResetDisplayListCanvas", "(JJII)V",
     reinterpret_cast<void*>(RecordingCanvas_nReset)},
    {"nFinishRecording", "(JJ)V",
     reinterpret_cast<void*>(RecordingCanvas_nFinish)},
    {"nDrawRenderNode", "(JJ)V",
     reinterpret_cast<void*>(RecordingCanvas_nDrawRenderNode)},
    {"nEnableZ", "(JZ)V", reinterpret_cast<void*>(RecordingCanvas_nEnableZ)},
    {"nDrawTextureLayer", "(JJ)V",
     reinterpret_cast<void*>(RecordingCanvas_nDrawTextureLayer)},
    {"nGetMaximumTextureWidth", "()I",
     reinterpret_cast<void*>(RecordingCanvas_nGetMaximumTextureWidth)},
    {"nGetMaximumTextureHeight", "()I",
     reinterpret_cast<void*>(RecordingCanvas_nGetMaximumTextureHeight)},
    {"nDrawCircle", "(JJJJJ)V",
     reinterpret_cast<void*>(RecordingCanvas_nDrawCircleProp)},
    {"nDrawRoundRect", "(JJJJJJJJ)V",
     reinterpret_cast<void*>(RecordingCanvas_nDrawRoundRectProp)},
    {"nDrawRipple", "(JJJJJJJIJ)V",
     reinterpret_cast<void*>(RecordingCanvas_nDrawRipple)},
    {"nDrawWebViewFunctor", "(JI)V",
     reinterpret_cast<void*>(RecordingCanvas_nDrawWebViewFunctor)},
};

// ── Text measurement + line breaking (android.graphics.text.*)
// ──────────────────────────────── Compose's text stack drives layout through
// MeasuredText (per-char advances + font metrics) and LineBreaker (greedy line
// breaking over those advances). a4l backs both with Skia SkFont — the same
// font/size each run's Paint carries — so text composes/measures/wraps.
// Advances are per-UTF-16 code unit (measured individually); adequate for
// layout width without full cluster shaping. The nInit/
// nAddStyleRun/nBuild/nComputeLineBreaks natives are normal JNI (env/jclass);
// the width/metric/ line getters + release funcs are @CriticalNative
// (handle-only) — see the ABI note on RecordingCanvas.
struct AclMtRun {
  const AclPaint* paint;
  int start;
  int end;
  bool replacement;
  float replaceWidth;
};
struct AclMtBuilder {
  std::vector<AclMtRun> runs;
};
struct AclMeasuredText {
  std::vector<float> adv;  // advance per UTF-16 code unit
  float ascent = 0,
        descent = 0;  // Skia convention: ascent negative, descent positive
};
struct AclLineBreaker {
  int breakStrategy = 0;
  bool justified = false;
};
struct AclLbResult {
  std::vector<int> offset;  // break offset (exclusive end index) per line
  std::vector<float> width, ascent, descent;
  std::vector<int> flag;
};
extern "C" void acl_free_measuredtext(void* p) {
  delete reinterpret_cast<AclMeasuredText*>(p);
}
extern "C" void acl_free_linebreaker(void* p) {
  delete reinterpret_cast<AclLineBreaker*>(p);
}
extern "C" void acl_free_lbresult(void* p) {
  delete reinterpret_cast<AclLbResult*>(p);
}

jlong MtBuilder_nInit(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new AclMtBuilder());
}
void MtBuilder_nAddStyleRun(JNIEnv*,
                            jclass,
                            jlong b,
                            jlong paint,
                            jint,
                            jint,
                            jint start,
                            jint end,
                            jboolean) {
  if (auto* bd = reinterpret_cast<AclMtBuilder*>(b))
    bd->runs.push_back(
        {reinterpret_cast<AclPaint*>(paint), start, end, false, 0.f});
}
void MtBuilder_nAddReplacementRun(JNIEnv*,
                                  jclass,
                                  jlong b,
                                  jlong paint,
                                  jint start,
                                  jint end,
                                  jfloat w) {
  if (auto* bd = reinterpret_cast<AclMtBuilder*>(b))
    bd->runs.push_back(
        {reinterpret_cast<AclPaint*>(paint), start, end, true, w});
}
jlong MtBuilder_nBuild(JNIEnv* env,
                       jclass,
                       jlong b,
                       jlong /*hint*/,
                       jcharArray text,
                       jboolean,
                       jboolean,
                       jboolean) {
  auto* bd = reinterpret_cast<AclMtBuilder*>(b);
  auto* mt = new AclMeasuredText();
  const jsize n = text ? env->GetArrayLength(text) : 0;
  mt->adv.assign(n, 0.f);
  jchar* chars = n ? env->GetCharArrayElements(text, nullptr) : nullptr;
  if (bd != nullptr && chars != nullptr) {
    for (const auto& r : bd->runs) {
      const int s = std::max(0, r.start), e = std::min<int>(n, r.end);
      if (r.replacement) {
        if (s < e)
          mt->adv[s] = r.replaceWidth;
        continue;
      }
      const AclPaint* ap = r.paint;
      if (ap == nullptr)
        continue;
      SkFontMetrics fm;
      ap->font.getMetrics(&fm);
      mt->ascent = std::min(mt->ascent, fm.fAscent);
      mt->descent = std::max(mt->descent, fm.fDescent);
      if (s < e)
        unit_advances(ap, chars + s, e - s,
                      &mt->adv[static_cast<std::size_t>(s)]);
    }
  }
  if (chars != nullptr)
    env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  if (mt->ascent == 0 && mt->descent == 0) {
    mt->ascent = -12.f;
    mt->descent = 4.f;
  }  // fallback metrics
  return reinterpret_cast<jlong>(mt);
}
void MtBuilder_nFree(JNIEnv*, jclass, jlong b) {
  delete reinterpret_cast<AclMtBuilder*>(b);
}

jfloat MeasuredText_nGetWidth(jlong p, jint start, jint end) {
  auto* mt = reinterpret_cast<AclMeasuredText*>(p);
  if (mt == nullptr)
    return 0.f;
  const int n = static_cast<int>(mt->adv.size());
  float w = 0.f;
  for (int i = std::max(0, start); i < std::min(n, end); ++i)
    w += mt->adv[i];
  return w;
}
jfloat MeasuredText_nGetCharWidthAt(jlong p, jint off) {
  auto* mt = reinterpret_cast<AclMeasuredText*>(p);
  return (mt != nullptr && off >= 0 && off < static_cast<int>(mt->adv.size()))
             ? mt->adv[off]
             : 0.f;
}
jint MeasuredText_nGetMemoryUsage(jlong p) {
  auto* mt = reinterpret_cast<AclMeasuredText*>(p);
  return mt ? static_cast<jint>(mt->adv.size() * sizeof(float)) : 0;
}
jlong MeasuredText_nGetReleaseFunc() {
  return reinterpret_cast<jlong>(&acl_free_measuredtext);
}
void MeasuredText_nGetBounds(JNIEnv* env,
                             jclass,
                             jlong p,
                             jcharArray,
                             jint start,
                             jint end,
                             jobject rect) {
  if (rect == nullptr)
    return;
  auto* mt = reinterpret_cast<AclMeasuredText*>(p);
  jclass rc = env->GetObjectClass(rect);
  const float w = MeasuredText_nGetWidth(p, start, end);
  env->SetIntField(rect, env->GetFieldID(rc, "left", "I"), 0);
  env->SetIntField(rect, env->GetFieldID(rc, "top", "I"),
                   mt ? static_cast<jint>(std::floor(mt->ascent)) : 0);
  env->SetIntField(rect, env->GetFieldID(rc, "right", "I"),
                   static_cast<jint>(std::ceil(w)));
  env->SetIntField(rect, env->GetFieldID(rc, "bottom", "I"),
                   mt ? static_cast<jint>(std::ceil(mt->descent)) : 0);
}

jlong LineBreaker_nInit(JNIEnv*,
                        jclass,
                        jint breakStrategy,
                        jint,
                        jboolean justified,
                        jintArray) {
  auto* lb = new AclLineBreaker();
  lb->breakStrategy = breakStrategy;
  lb->justified = justified;
  return reinterpret_cast<jlong>(lb);
}
jlong LineBreaker_nGetReleaseFunc() {
  return reinterpret_cast<jlong>(&acl_free_linebreaker);
}
jlong LineBreaker_nGetReleaseResultFunc() {
  return reinterpret_cast<jlong>(&acl_free_lbresult);
}
// Greedy line break over the MeasuredText advances: accumulate width, wrap at
// the last space that fit (or hard-break on '\n'). firstWidth applies to the
// first firstWidthLineCount lines, restWidth after. Good enough for Compose
// Text/paragraph layout; not Knuth-Plass optimal.
jlong LineBreaker_nComputeLineBreaks(JNIEnv* env,
                                     jclass,
                                     jlong /*lb*/,
                                     jcharArray text,
                                     jlong mtPtr,
                                     jint length,
                                     jfloat firstWidth,
                                     jint firstWidthLineCount,
                                     jfloat restWidth,
                                     jfloatArray,
                                     jfloat,
                                     jint) {
  auto* mt = reinterpret_cast<AclMeasuredText*>(mtPtr);
  auto* res = new AclLbResult();
  const float asc = mt ? mt->ascent : -12.f, desc = mt ? mt->descent : 4.f;
  jchar* chars = (text != nullptr && length > 0)
                     ? env->GetCharArrayElements(text, nullptr)
                     : nullptr;
  const auto advAt = [&](int i) -> float {
    return (mt != nullptr && i >= 0 && i < static_cast<int>(mt->adv.size()))
               ? mt->adv[i]
               : 0.f;
  };
  const auto emit = [&](int end, float w) {
    res->offset.push_back(end);
    res->width.push_back(w);
    res->ascent.push_back(asc);
    res->descent.push_back(desc);
    res->flag.push_back(0);
  };
  int lineStart = 0, lineNo = 0, lastBreak = -1;
  float lineW = 0.f, breakW = 0.f;
  for (int i = 0; i < length; ++i) {
    const jchar u = chars ? chars[i] : 0;
    if (u == '\n') {  // hard break
      emit(i + 1, lineW);
      lineStart = i + 1;
      ++lineNo;
      lineW = 0.f;
      lastBreak = -1;
      breakW = 0.f;
      continue;
    }
    const float a = advAt(i);
    const float limit = (lineNo < firstWidthLineCount) ? firstWidth : restWidth;
    if (lineW + a > limit &&
        lastBreak > lineStart) {  // wrap at last fitting space
      emit(lastBreak, breakW);
      lineStart = lastBreak;
      ++lineNo;
      lastBreak = -1;
      breakW = 0.f;
      lineW = 0.f;
      for (int k = lineStart; k <= i; ++k)
        lineW += advAt(k);
    } else {
      lineW += a;
    }
    if (u == ' ' || u == '\t') {
      lastBreak = i + 1;
      breakW = lineW;
    }
  }
  if (lineStart < length || res->offset.empty())
    emit(length, lineW);  // trailing / empty line
  if (chars != nullptr)
    env->ReleaseCharArrayElements(text, chars, JNI_ABORT);
  return reinterpret_cast<jlong>(res);
}
jint LineBreaker_nGetLineCount(jlong p) {
  auto* r = reinterpret_cast<AclLbResult*>(p);
  return r ? static_cast<jint>(r->offset.size()) : 0;
}
jint LineBreaker_nGetLineBreakOffset(jlong p, jint i) {
  auto* r = reinterpret_cast<AclLbResult*>(p);
  return (r && i >= 0 && i < static_cast<int>(r->offset.size())) ? r->offset[i]
                                                                 : 0;
}
jfloat LineBreaker_nGetLineWidth(jlong p, jint i) {
  auto* r = reinterpret_cast<AclLbResult*>(p);
  return (r && i >= 0 && i < static_cast<int>(r->width.size())) ? r->width[i]
                                                                : 0.f;
}
jfloat LineBreaker_nGetLineAscent(jlong p, jint i) {
  auto* r = reinterpret_cast<AclLbResult*>(p);
  return (r && i >= 0 && i < static_cast<int>(r->ascent.size())) ? r->ascent[i]
                                                                 : 0.f;
}
jfloat LineBreaker_nGetLineDescent(jlong p, jint i) {
  auto* r = reinterpret_cast<AclLbResult*>(p);
  return (r && i >= 0 && i < static_cast<int>(r->descent.size()))
             ? r->descent[i]
             : 0.f;
}
jint LineBreaker_nGetLineFlag(jlong p, jint i) {
  auto* r = reinterpret_cast<AclLbResult*>(p);
  return (r && i >= 0 && i < static_cast<int>(r->flag.size())) ? r->flag[i] : 0;
}

const JNINativeMethod kMeasuredTextBuilder[] = {
    {"nInitBuilder", "()J", reinterpret_cast<void*>(MtBuilder_nInit)},
    {"nAddStyleRun", "(JJIIIIZ)V",
     reinterpret_cast<void*>(MtBuilder_nAddStyleRun)},
    {"nAddReplacementRun", "(JJIIF)V",
     reinterpret_cast<void*>(MtBuilder_nAddReplacementRun)},
    {"nBuildMeasuredText", "(JJ[CZZZ)J",
     reinterpret_cast<void*>(MtBuilder_nBuild)},
    {"nFreeBuilder", "(J)V", reinterpret_cast<void*>(MtBuilder_nFree)},
};
const JNINativeMethod kMeasuredText[] = {
    {"nGetWidth", "(JII)F", reinterpret_cast<void*>(MeasuredText_nGetWidth)},
    {"nGetCharWidthAt", "(JI)F",
     reinterpret_cast<void*>(MeasuredText_nGetCharWidthAt)},
    {"nGetMemoryUsage", "(J)I",
     reinterpret_cast<void*>(MeasuredText_nGetMemoryUsage)},
    {"nGetReleaseFunc", "()J",
     reinterpret_cast<void*>(MeasuredText_nGetReleaseFunc)},
    {"nGetBounds", "(J[CIILandroid/graphics/Rect;)V",
     reinterpret_cast<void*>(MeasuredText_nGetBounds)},
};
const JNINativeMethod kLineBreaker[] = {
    {"nInit", "(IIZ[I)J", reinterpret_cast<void*>(LineBreaker_nInit)},
    {"nGetReleaseFunc", "()J",
     reinterpret_cast<void*>(LineBreaker_nGetReleaseFunc)},
    {"nComputeLineBreaks", "(J[CJIFIF[FFI)J",
     reinterpret_cast<void*>(LineBreaker_nComputeLineBreaks)},
    {"nGetLineCount", "(J)I",
     reinterpret_cast<void*>(LineBreaker_nGetLineCount)},
    {"nGetLineBreakOffset", "(JI)I",
     reinterpret_cast<void*>(LineBreaker_nGetLineBreakOffset)},
    {"nGetLineWidth", "(JI)F",
     reinterpret_cast<void*>(LineBreaker_nGetLineWidth)},
    {"nGetLineAscent", "(JI)F",
     reinterpret_cast<void*>(LineBreaker_nGetLineAscent)},
    {"nGetLineDescent", "(JI)F",
     reinterpret_cast<void*>(LineBreaker_nGetLineDescent)},
    {"nGetLineFlag", "(JI)I",
     reinterpret_cast<void*>(LineBreaker_nGetLineFlag)},
    {"nGetReleaseResultFunc", "()J",
     reinterpret_cast<void*>(LineBreaker_nGetReleaseResultFunc)},
};

// ── android.graphics.RuntimeShader (AGSL/SkSL runtime effects)
// ───────────────────────────────── The Material touch ripple (RippleShader),
// blur, and app custom shaders build an SkRuntimeEffect from an AGSL program,
// push uniforms, then make an SkShader. a4l backs it with Skia's
// SkRuntimeEffect + SkRuntimeShaderBuilder. If the AGSL doesn't compile under
// this Skia (version skew), the builder keeps a null effect and makeShader
// yields a transparent shader so the draw completes without crashing (the
// effect just doesn't paint). All natives are normal JNI.
struct AclRuntimeShaderBuilder {
  sk_sp<SkRuntimeEffect> effect;
  SkRuntimeShaderBuilder* builder = nullptr;
  ~AclRuntimeShaderBuilder() { delete builder; }
};
extern "C" void acl_free_runtime_builder(void* p) {
  delete reinterpret_cast<AclRuntimeShaderBuilder*>(p);
}

jlong RuntimeShader_nGetFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&acl_free_runtime_builder);
}
jlong RuntimeShader_nCreateBuilder(JNIEnv* env, jclass, jstring agsl) {
  auto* b = new AclRuntimeShaderBuilder();
  if (agsl != nullptr) {
    const char* s = env->GetStringUTFChars(agsl, nullptr);
    if (s != nullptr) {
      SkRuntimeEffect::Result r = SkRuntimeEffect::MakeForShader(SkString(s));
      env->ReleaseStringUTFChars(agsl, s);
      if (r.effect != nullptr) {
        b->effect = r.effect;
        b->builder = new SkRuntimeShaderBuilder(r.effect);
      }
    }
  }
  return reinterpret_cast<jlong>(b);
}
jlong RuntimeShader_nCreateShader(JNIEnv*,
                                  jclass,
                                  jlong builderPtr,
                                  jlong matrixPtr) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(builderPtr);
  sk_sp<SkShader> shader;
  if (b != nullptr && b->builder != nullptr) {
    shader =
        b->builder->makeShader(reinterpret_cast<const SkMatrix*>(matrixPtr));
  }
  if (shader == nullptr)
    shader = SkShaders::Color(SK_ColorTRANSPARENT);  // never crash the draw
  return reinterpret_cast<jlong>(
      shader.release());  // freed by the Shader finalizer (free_shader)
}
// uniform(name).set(vals, count): count is the ELEMENT count; a size mismatch
// is silently ignored (Skia returns false without writing), so a stale/absent
// uniform never corrupts state.
void RuntimeShader_nUpdateUniformsFloatArr(JNIEnv* env,
                                           jclass,
                                           jlong bp,
                                           jstring name,
                                           jfloatArray values,
                                           jboolean /*isColor*/) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(bp);
  if (b == nullptr || b->builder == nullptr || name == nullptr ||
      values == nullptr)
    return;
  const char* nm = env->GetStringUTFChars(name, nullptr);
  const jsize n = env->GetArrayLength(values);
  jfloat* v = env->GetFloatArrayElements(values, nullptr);
  if (nm != nullptr && v != nullptr)
    b->builder->uniform(nm).set(v, static_cast<int>(n));
  if (v != nullptr)
    env->ReleaseFloatArrayElements(values, v, JNI_ABORT);
  if (nm != nullptr)
    env->ReleaseStringUTFChars(name, nm);
}
void RuntimeShader_nUpdateUniformsFloats(JNIEnv* env,
                                         jclass,
                                         jlong bp,
                                         jstring name,
                                         jfloat f1,
                                         jfloat f2,
                                         jfloat f3,
                                         jfloat f4,
                                         jint count) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(bp);
  if (b == nullptr || b->builder == nullptr || name == nullptr)
    return;
  const char* nm = env->GetStringUTFChars(name, nullptr);
  const float vals[4] = {f1, f2, f3, f4};
  if (nm != nullptr)
    b->builder->uniform(nm).set(vals, (count > 0 && count <= 4) ? count : 1);
  if (nm != nullptr)
    env->ReleaseStringUTFChars(name, nm);
}
void RuntimeShader_nUpdateUniformsIntArr(JNIEnv* env,
                                         jclass,
                                         jlong bp,
                                         jstring name,
                                         jintArray values) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(bp);
  if (b == nullptr || b->builder == nullptr || name == nullptr ||
      values == nullptr)
    return;
  const char* nm = env->GetStringUTFChars(name, nullptr);
  const jsize n = env->GetArrayLength(values);
  jint* v = env->GetIntArrayElements(values, nullptr);
  if (nm != nullptr && v != nullptr)
    b->builder->uniform(nm).set(reinterpret_cast<const int*>(v),
                                static_cast<int>(n));
  if (v != nullptr)
    env->ReleaseIntArrayElements(values, v, JNI_ABORT);
  if (nm != nullptr)
    env->ReleaseStringUTFChars(name, nm);
}
void RuntimeShader_nUpdateUniformsInts(JNIEnv* env,
                                       jclass,
                                       jlong bp,
                                       jstring name,
                                       jint i1,
                                       jint i2,
                                       jint i3,
                                       jint i4,
                                       jint count) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(bp);
  if (b == nullptr || b->builder == nullptr || name == nullptr)
    return;
  const char* nm = env->GetStringUTFChars(name, nullptr);
  const int vals[4] = {i1, i2, i3, i4};
  if (nm != nullptr)
    b->builder->uniform(nm).set(vals, (count > 0 && count <= 4) ? count : 1);
  if (nm != nullptr)
    env->ReleaseStringUTFChars(name, nm);
}
void RuntimeShader_nUpdateShader(JNIEnv* env,
                                 jclass,
                                 jlong bp,
                                 jstring name,
                                 jlong shaderPtr) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(bp);
  if (b == nullptr || b->builder == nullptr || name == nullptr)
    return;
  const char* nm = env->GetStringUTFChars(name, nullptr);
  if (nm != nullptr)
    b->builder->child(nm) = sk_ref_sp(reinterpret_cast<SkShader*>(shaderPtr));
  if (nm != nullptr)
    env->ReleaseStringUTFChars(name, nm);
}

const JNINativeMethod kRuntimeShader[] = {
    {"nativeGetFinalizer", "()J",
     reinterpret_cast<void*>(RuntimeShader_nGetFinalizer)},
    {"nativeCreateBuilder", "(Ljava/lang/String;)J",
     reinterpret_cast<void*>(RuntimeShader_nCreateBuilder)},
    {"nativeCreateShader", "(JJ)J",
     reinterpret_cast<void*>(RuntimeShader_nCreateShader)},
    {"nativeUpdateUniforms", "(JLjava/lang/String;[FZ)V",
     reinterpret_cast<void*>(RuntimeShader_nUpdateUniformsFloatArr)},
    {"nativeUpdateUniforms", "(JLjava/lang/String;FFFFI)V",
     reinterpret_cast<void*>(RuntimeShader_nUpdateUniformsFloats)},
    {"nativeUpdateUniforms", "(JLjava/lang/String;[I)V",
     reinterpret_cast<void*>(RuntimeShader_nUpdateUniformsIntArr)},
    {"nativeUpdateUniforms", "(JLjava/lang/String;IIIII)V",
     reinterpret_cast<void*>(RuntimeShader_nUpdateUniformsInts)},
    {"nativeUpdateShader", "(JLjava/lang/String;J)V",
     reinterpret_cast<void*>(RuntimeShader_nUpdateShader)},
};

const JNINativeMethod kCanvas[] = {
    {"nInitRaster", "(J)J", reinterpret_cast<void*>(Canvas_nInitRaster)},
    {"nSetBitmap", "(JJ)V", reinterpret_cast<void*>(Canvas_nSetBitmap)},
    {"nGetNativeFinalizer", "()J",
     reinterpret_cast<void*>(Canvas_nGetNativeFinalizer)},
    {"nGetWidth", "(J)I",
     reinterpret_cast<void*>(Canvas_nGetWidth)},  // @CriticalNative
    {"nGetHeight", "(J)I",
     reinterpret_cast<void*>(Canvas_nGetHeight)},  // @CriticalNative
    // @CriticalNative transform/clip (handle-only).
    {"nSave", "(JI)I", reinterpret_cast<void*>(Canvas_nSave)},
    {"nSaveLayerAlpha", "(JFFFFI)I",
     reinterpret_cast<void*>(Canvas_nSaveLayerAlpha)},
    {"nSaveLayer", "(JFFFFJ)I", reinterpret_cast<void*>(Canvas_nSaveLayer)},
    {"nSkew", "(JFF)V", reinterpret_cast<void*>(Canvas_nSkew)},
    {"nIsOpaque", "(J)Z", reinterpret_cast<void*>(Canvas_nIsOpaque)},
    {"nRestore", "(J)Z", reinterpret_cast<void*>(Canvas_nRestore)},
    {"nRestoreToCount", "(JI)V",
     reinterpret_cast<void*>(Canvas_nRestoreToCount)},
    {"nSaveUnclippedLayer", "(JIIII)I",
     reinterpret_cast<void*>(Canvas_nSaveUnclippedLayer)},
    {"nRestoreUnclippedLayer", "(JIJ)V",
     reinterpret_cast<void*>(Canvas_nRestoreUnclippedLayer)},
    {"nGetSaveCount", "(J)I", reinterpret_cast<void*>(Canvas_nGetSaveCount)},
    {"nTranslate", "(JFF)V", reinterpret_cast<void*>(Canvas_nTranslate)},
    {"nScale", "(JFF)V", reinterpret_cast<void*>(Canvas_nScale)},
    {"nRotate", "(JF)V", reinterpret_cast<void*>(Canvas_nRotate)},
    {"nClipRect", "(JFFFFI)Z", reinterpret_cast<void*>(Canvas_nClipRect)},
    {"nClipPath", "(JJI)Z", reinterpret_cast<void*>(Canvas_nClipPath)},
    {"nGetClipBounds", "(JLandroid/graphics/Rect;)Z",
     reinterpret_cast<void*>(Canvas_nGetClipBounds)},
    {"nConcat", "(JJ)V", reinterpret_cast<void*>(Canvas_nConcat)},
    {"nSetMatrix", "(JJ)V", reinterpret_cast<void*>(Canvas_nSetMatrix)},
    {"nGetMatrix", "(JJ)V", reinterpret_cast<void*>(Canvas_nGetMatrix)},
    {"nQuickReject", "(JFFFF)Z",
     reinterpret_cast<void*>(Canvas_nQuickRejectRect)},
    {"nQuickReject", "(JJ)Z", reinterpret_cast<void*>(Canvas_nQuickRejectPath)},
};
const JNINativeMethod kCamera[] = {
    {"nativeConstructor", "()V",
     reinterpret_cast<void*>(Camera_nativeConstructor)},
    {"nativeDestructor", "()V",
     reinterpret_cast<void*>(Camera_nativeDestructor)},
    {"save", "()V", reinterpret_cast<void*>(Camera_save)},
    {"restore", "()V", reinterpret_cast<void*>(Camera_restore)},
    {"translate", "(FFF)V", reinterpret_cast<void*>(Camera_translate)},
    {"rotateX", "(F)V", reinterpret_cast<void*>(Camera_rotateX)},
    {"rotateY", "(F)V", reinterpret_cast<void*>(Camera_rotateY)},
    {"rotateZ", "(F)V", reinterpret_cast<void*>(Camera_rotateZ)},
    {"rotate", "(FFF)V", reinterpret_cast<void*>(Camera_rotate)},
    {"setLocation", "(FFF)V", reinterpret_cast<void*>(Camera_setLocation)},
    {"getLocationX", "()F", reinterpret_cast<void*>(Camera_getLocationX)},
    {"getLocationY", "()F", reinterpret_cast<void*>(Camera_getLocationY)},
    {"getLocationZ", "()F", reinterpret_cast<void*>(Camera_getLocationZ)},
    {"nativeGetMatrix", "(J)V",
     reinterpret_cast<void*>(Camera_nativeGetMatrix)},
    {"nativeApplyToCanvas", "(J)V",
     reinterpret_cast<void*>(Camera_nativeApplyToCanvas)},
    {"dotWithNormal", "(FFF)F", reinterpret_cast<void*>(Camera_dotWithNormal)},
};
const JNINativeMethod kMatrix[] = {
    {"nCreate", "(J)J", reinterpret_cast<void*>(Matrix_nCreate)},
    {"nGetNativeFinalizer", "()J",
     reinterpret_cast<void*>(Matrix_nGetNativeFinalizer)},
    {"nGetValues", "(J[F)V", reinterpret_cast<void*>(Matrix_nGetValues)},
    {"nSetValues", "(J[F)V", reinterpret_cast<void*>(Matrix_nSetValues)},
    {"nReset", "(J)V", reinterpret_cast<void*>(Matrix_nReset)},
    {"nSet", "(JJ)V", reinterpret_cast<void*>(Matrix_nSet)},
    {"nSetConcat", "(JJJ)V", reinterpret_cast<void*>(Matrix_nSetConcat)},
    {"nSetTranslate", "(JFF)V", reinterpret_cast<void*>(Matrix_nSetTranslate)},
    {"nSetScale", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nSetScale4)},
    {"nSetScale", "(JFF)V", reinterpret_cast<void*>(Matrix_nSetScale2)},
    {"nSetRotate", "(JFFF)V", reinterpret_cast<void*>(Matrix_nSetRotate3)},
    {"nSetRotate", "(JF)V", reinterpret_cast<void*>(Matrix_nSetRotate1)},
    {"nSetSkew", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nSetSkew4)},
    {"nSetSkew", "(JFF)V", reinterpret_cast<void*>(Matrix_nSetSkew2)},
    {"nSetSinCos", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nSetSinCos4)},
    {"nSetSinCos", "(JFF)V", reinterpret_cast<void*>(Matrix_nSetSinCos2)},
    {"nPreTranslate", "(JFF)V", reinterpret_cast<void*>(Matrix_nPreTranslate)},
    {"nPreScale", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nPreScale4)},
    {"nPreScale", "(JFF)V", reinterpret_cast<void*>(Matrix_nPreScale2)},
    {"nPreRotate", "(JFFF)V", reinterpret_cast<void*>(Matrix_nPreRotate3)},
    {"nPreRotate", "(JF)V", reinterpret_cast<void*>(Matrix_nPreRotate1)},
    {"nPreSkew", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nPreSkew4)},
    {"nPreSkew", "(JFF)V", reinterpret_cast<void*>(Matrix_nPreSkew2)},
    {"nPreConcat", "(JJ)V", reinterpret_cast<void*>(Matrix_nPreConcat)},
    {"nPostTranslate", "(JFF)V",
     reinterpret_cast<void*>(Matrix_nPostTranslate)},
    {"nPostScale", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nPostScale4)},
    {"nPostScale", "(JFF)V", reinterpret_cast<void*>(Matrix_nPostScale2)},
    {"nPostRotate", "(JFFF)V", reinterpret_cast<void*>(Matrix_nPostRotate3)},
    {"nPostRotate", "(JF)V", reinterpret_cast<void*>(Matrix_nPostRotate1)},
    {"nPostSkew", "(JFFFF)V", reinterpret_cast<void*>(Matrix_nPostSkew4)},
    {"nPostSkew", "(JFF)V", reinterpret_cast<void*>(Matrix_nPostSkew2)},
    {"nPostConcat", "(JJ)V", reinterpret_cast<void*>(Matrix_nPostConcat)},
    {"nInvert", "(JJ)Z", reinterpret_cast<void*>(Matrix_nInvert)},
    {"nIsIdentity", "(J)Z", reinterpret_cast<void*>(Matrix_nIsIdentity)},
    {"nIsAffine", "(J)Z", reinterpret_cast<void*>(Matrix_nIsAffine)},
    {"nRectStaysRect", "(J)Z", reinterpret_cast<void*>(Matrix_nRectStaysRect)},
    {"nEquals", "(JJ)Z", reinterpret_cast<void*>(Matrix_nEquals)},
    {"nMapRadius", "(JF)F", reinterpret_cast<void*>(Matrix_nMapRadius)},
    {"nMapRect", "(JLandroid/graphics/RectF;Landroid/graphics/RectF;)Z",
     reinterpret_cast<void*>(Matrix_nMapRect)},
    {"nMapPoints", "(J[FI[FIIZ)V", reinterpret_cast<void*>(Matrix_nMapPoints)},
    {"nSetRectToRect", "(JLandroid/graphics/RectF;Landroid/graphics/RectF;I)Z",
     reinterpret_cast<void*>(Matrix_nSetRectToRect)},
    {"nSetPolyToPoly", "(J[FI[FII)Z",
     reinterpret_cast<void*>(Matrix_nSetPolyToPoly)},
};
const JNINativeMethod kBaseCanvas[] = {
    {"nDrawColor", "(JII)V", reinterpret_cast<void*>(Canvas_nDrawColor)},
    {"nDrawRect", "(JFFFFJ)V", reinterpret_cast<void*>(Canvas_nDrawRect)},
    {"nDrawLine", "(JFFFFJ)V", reinterpret_cast<void*>(Canvas_nDrawLine)},
    {"nDrawPoint", "(JFFJ)V", reinterpret_cast<void*>(Canvas_nDrawPoint)},
    {"nDrawPoints", "(J[FIIJ)V", reinterpret_cast<void*>(Canvas_nDrawPoints)},
    {"nDrawLines", "(J[FIIJ)V", reinterpret_cast<void*>(Canvas_nDrawLines)},
    {"nDrawOval", "(JFFFFJ)V", reinterpret_cast<void*>(Canvas_nDrawOval)},
    {"nDrawCircle", "(JFFFJ)V", reinterpret_cast<void*>(Canvas_nDrawCircle)},
    {"nDrawArc", "(JFFFFFFZJ)V", reinterpret_cast<void*>(Canvas_nDrawArc)},
    {"nDrawRoundRect", "(JFFFFFFJ)V",
     reinterpret_cast<void*>(Canvas_nDrawRoundRect)},
    {"nDrawPaint", "(JJ)V", reinterpret_cast<void*>(Canvas_nDrawPaint)},
    {"nDrawDoubleRoundRect", "(JFFFFFFFFFFFFJ)V",
     reinterpret_cast<void*>(Canvas_nDrawDoubleRoundRectXY)},
    {"nDrawDoubleRoundRect", "(JFFFF[FFFFF[FJ)V",
     reinterpret_cast<void*>(Canvas_nDrawDoubleRoundRectRadii)},
    {"nDrawRegion", "(JJJ)V", reinterpret_cast<void*>(Canvas_nDrawRegion)},
    {"nDrawText", "(JLjava/lang/String;IIFFIJ)V",
     reinterpret_cast<void*>(Canvas_nDrawText)},
    {"nDrawText", "(J[CIIFFIJ)V",
     reinterpret_cast<void*>(Canvas_nDrawTextChars)},
    {"nDrawTextRun", "(JLjava/lang/String;IIIIFFZJ)V",
     reinterpret_cast<void*>(Canvas_nDrawTextRunString)},
    {"nDrawTextRun", "(J[CIIIIFFZJJ)V",
     reinterpret_cast<void*>(Canvas_nDrawTextRunChars)},
    {"nDrawGlyphs", "(J[I[FIIIJJ)V",
     reinterpret_cast<void*>(Canvas_nDrawGlyphs)},
    {"nDrawTextOnPath", "(J[CIIJFFIJ)V",
     reinterpret_cast<void*>(Canvas_nDrawTextOnPathChars)},
    {"nDrawTextOnPath", "(JLjava/lang/String;JFFIJ)V",
     reinterpret_cast<void*>(Canvas_nDrawTextOnPathString)},
    {"nDrawBitmap", "(JJFFJIII)V", reinterpret_cast<void*>(Canvas_nDrawBitmap)},
    {"nDrawBitmap", "(JJFFFFFFFFJII)V",
     reinterpret_cast<void*>(Canvas_nDrawBitmapRect)},
    {"nDrawBitmapMatrix", "(JJJJ)V",
     reinterpret_cast<void*>(Canvas_nDrawBitmapMatrix)},
    {"nDrawNinePatch", "(JJJFFFFJII)V",
     reinterpret_cast<void*>(Canvas_nDrawNinePatch)},
    {"nDrawPath", "(JJJ)V", reinterpret_cast<void*>(Canvas_nDrawPath)},
};
// android.graphics.PathMeasure — arc-length traversal of a Path (progress arcs,
// path-following animations). Backed by SkPathMeasure. Plain JNI (normal
// env/jclass ABI; not @CriticalNative — the by-name __JZ fallback in the
// UnsatisfiedLinkError confirms this).
jlong PathMeasure_nCreate(JNIEnv*,
                          jclass,
                          jlong pathPtr,
                          jboolean forceClosed) {
  auto* path = reinterpret_cast<SkPath*>(pathPtr);
  return reinterpret_cast<jlong>(path != nullptr
                                     ? new SkPathMeasure(*path, forceClosed)
                                     : new SkPathMeasure());
}
void PathMeasure_nSetPath(JNIEnv*,
                          jclass,
                          jlong ptr,
                          jlong pathPtr,
                          jboolean forceClosed) {
  if (auto* m = reinterpret_cast<SkPathMeasure*>(ptr))
    m->setPath(reinterpret_cast<SkPath*>(pathPtr), forceClosed);
}
jfloat PathMeasure_nGetLength(JNIEnv*, jclass, jlong ptr) {
  auto* m = reinterpret_cast<SkPathMeasure*>(ptr);
  return m != nullptr ? m->getLength() : 0.0f;
}
jboolean PathMeasure_nGetPosTan(JNIEnv* env,
                                jclass,
                                jlong ptr,
                                jfloat distance,
                                jfloatArray posA,
                                jfloatArray tanA) {
  auto* m = reinterpret_cast<SkPathMeasure*>(ptr);
  if (m == nullptr)
    return JNI_FALSE;
  SkPoint pos{};
  SkVector tan{};
  if (!m->getPosTan(distance, &pos, &tan))
    return JNI_FALSE;
  if (posA != nullptr) {
    jfloat v[2] = {pos.x(), pos.y()};
    env->SetFloatArrayRegion(posA, 0, 2, v);
  }
  if (tanA != nullptr) {
    jfloat v[2] = {tan.x(), tan.y()};
    env->SetFloatArrayRegion(tanA, 0, 2, v);
  }
  return JNI_TRUE;
}
jboolean PathMeasure_nGetMatrix(JNIEnv*,
                                jclass,
                                jlong ptr,
                                jfloat distance,
                                jlong matPtr,
                                jint flags) {
  auto* m = reinterpret_cast<SkPathMeasure*>(ptr);
  auto* mat = reinterpret_cast<SkMatrix*>(matPtr);
  if (m == nullptr || mat == nullptr)
    return JNI_FALSE;
  return m->getMatrix(distance, mat,
                      static_cast<SkPathMeasure::MatrixFlags>(flags))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean PathMeasure_nGetSegment(JNIEnv*,
                                 jclass,
                                 jlong ptr,
                                 jfloat startD,
                                 jfloat stopD,
                                 jlong pathPtr,
                                 jboolean startWithMoveTo) {
  auto* m = reinterpret_cast<SkPathMeasure*>(ptr);
  auto* dst = reinterpret_cast<SkPath*>(pathPtr);
  if (m == nullptr || dst == nullptr)
    return JNI_FALSE;
  return m->getSegment(startD, stopD, dst, startWithMoveTo) ? JNI_TRUE
                                                            : JNI_FALSE;
}
jboolean PathMeasure_nIsClosed(JNIEnv*, jclass, jlong ptr) {
  auto* m = reinterpret_cast<SkPathMeasure*>(ptr);
  return (m != nullptr && m->isClosed()) ? JNI_TRUE : JNI_FALSE;
}
jboolean PathMeasure_nNextContour(JNIEnv*, jclass, jlong ptr) {
  auto* m = reinterpret_cast<SkPathMeasure*>(ptr);
  return (m != nullptr && m->nextContour()) ? JNI_TRUE : JNI_FALSE;
}
void PathMeasure_nDestroy(JNIEnv*, jclass, jlong ptr) {
  delete reinterpret_cast<SkPathMeasure*>(ptr);
}
const JNINativeMethod kPathMeasure[] = {
    {"native_create", "(JZ)J", reinterpret_cast<void*>(PathMeasure_nCreate)},
    {"native_setPath", "(JJZ)V", reinterpret_cast<void*>(PathMeasure_nSetPath)},
    {"native_getLength", "(J)F",
     reinterpret_cast<void*>(PathMeasure_nGetLength)},
    {"native_getPosTan", "(JF[F[F)Z",
     reinterpret_cast<void*>(PathMeasure_nGetPosTan)},
    {"native_getMatrix", "(JFJI)Z",
     reinterpret_cast<void*>(PathMeasure_nGetMatrix)},
    {"native_getSegment", "(JFFJZ)Z",
     reinterpret_cast<void*>(PathMeasure_nGetSegment)},
    {"native_isClosed", "(J)Z", reinterpret_cast<void*>(PathMeasure_nIsClosed)},
    {"native_nextContour", "(J)Z",
     reinterpret_cast<void*>(PathMeasure_nNextContour)},
    {"native_destroy", "(J)V", reinterpret_cast<void*>(PathMeasure_nDestroy)},
};
const JNINativeMethod kPath[] = {
    {"nInit", "()J", reinterpret_cast<void*>(Path_nInit)},
    {"nInit", "(J)J",
     reinterpret_cast<void*>(Path_nInitCopy)},  // Path(Path) copy ctor
    {"nGetFinalizer", "()J", reinterpret_cast<void*>(Path_nGetFinalizer)},
    {"nMoveTo", "(JFF)V", reinterpret_cast<void*>(Path_nMoveTo)},
    {"nLineTo", "(JFF)V", reinterpret_cast<void*>(Path_nLineTo)},
    {"nQuadTo", "(JFFFF)V", reinterpret_cast<void*>(Path_nQuadTo)},
    {"nCubicTo", "(JFFFFFF)V", reinterpret_cast<void*>(Path_nCubicTo)},
    {"nClose", "(J)V", reinterpret_cast<void*>(Path_nClose)},
    {"nAddRect", "(JFFFFI)V", reinterpret_cast<void*>(Path_nAddRect)},
    {"nAddOval", "(JFFFFI)V", reinterpret_cast<void*>(Path_nAddOval)},
    {"nAddCircle", "(JFFFI)V", reinterpret_cast<void*>(Path_nAddCircle)},
    {"nAddRoundRect", "(JFFFFFFI)V",
     reinterpret_cast<void*>(Path_nAddRoundRect)},
    {"nAddRoundRect", "(JFFFF[FI)V",
     reinterpret_cast<void*>(Path_nAddRoundRect8)},
    {"nApproximate", "(JF)[F", reinterpret_cast<void*>(Path_nApproximate)},
    {"nRMoveTo", "(JFF)V", reinterpret_cast<void*>(Path_nRMoveTo)},
    {"nRLineTo", "(JFF)V", reinterpret_cast<void*>(Path_nRLineTo)},
    {"nRQuadTo", "(JFFFF)V", reinterpret_cast<void*>(Path_nRQuadTo)},
    {"nRCubicTo", "(JFFFFFF)V", reinterpret_cast<void*>(Path_nRCubicTo)},
    {"nArcTo", "(JFFFFFFZ)V", reinterpret_cast<void*>(Path_nArcTo)},
    {"nAddArc", "(JFFFFFF)V", reinterpret_cast<void*>(Path_nAddArc)},
    {"nAddPath", "(JJ)V", reinterpret_cast<void*>(Path_nAddPath)},
    {"nAddPath", "(JJFF)V", reinterpret_cast<void*>(Path_nAddPathOffset)},
    {"nAddPath", "(JJJ)V", reinterpret_cast<void*>(Path_nAddPathMatrix)},
    {"nOffset", "(JFF)V", reinterpret_cast<void*>(Path_nOffset)},
    {"nSet", "(JJ)V", reinterpret_cast<void*>(Path_nSet)},
    {"nTransform", "(JJ)V", reinterpret_cast<void*>(Path_nTransform)},
    {"nTransform", "(JJJ)V", reinterpret_cast<void*>(Path_nTransformDst)},
    {"nSetLastPoint", "(JFF)V", reinterpret_cast<void*>(Path_nSetLastPoint)},
    {"nIncReserve", "(JI)V", reinterpret_cast<void*>(Path_nIncReserve)},
    {"nComputeBounds", "(JLandroid/graphics/RectF;)V",
     reinterpret_cast<void*>(Path_nComputeBounds)},
    {"nIsRect", "(JLandroid/graphics/RectF;)Z",
     reinterpret_cast<void*>(Path_nIsRect)},
    {"nOp", "(JJIJ)Z", reinterpret_cast<void*>(Path_nOp)},
    {"nIsEmpty", "(J)Z", reinterpret_cast<void*>(Path_nIsEmpty)},
    {"nIsConvex", "(J)Z", reinterpret_cast<void*>(Path_nIsConvex)},
    // @CriticalNative (handle-only).
    {"nReset", "(J)V", reinterpret_cast<void*>(Path_nReset)},
    {"nRewind", "(J)V", reinterpret_cast<void*>(Path_nRewind)},
    {"nSetFillType", "(JI)V", reinterpret_cast<void*>(Path_nSetFillType)},
    {"nGetFillType", "(J)I", reinterpret_cast<void*>(Path_nGetFillType)},
};
const JNINativeMethod kPaint[] = {
    {"nInit", "()J", reinterpret_cast<void*>(Paint_nInit)},
    {"nInitWithPaint", "(J)J", reinterpret_cast<void*>(Paint_nInitWithPaint)},
    {"nSet", "(JJ)V", reinterpret_cast<void*>(Paint_nSet)},
    {"nGetTextSize", "(J)F", reinterpret_cast<void*>(Paint_nGetTextSize)},
    {"nGetStyle", "(J)I", reinterpret_cast<void*>(Paint_nGetStyle)},
    {"nGetStrokeCap", "(J)I", reinterpret_cast<void*>(Paint_nGetStrokeCap)},
    {"nGetStrokeJoin", "(J)I", reinterpret_cast<void*>(Paint_nGetStrokeJoin)},
    {"nSetStrokeJoin", "(JI)V", reinterpret_cast<void*>(Paint_nSetStrokeJoin)},
    {"nGetStrokeMiter", "(J)F", reinterpret_cast<void*>(Paint_nGetStrokeMiter)},
    {"nGetStrokeWidth", "(J)F", reinterpret_cast<void*>(Paint_nGetStrokeWidth)},
    {"nSetStrokeMiter", "(JF)V",
     reinterpret_cast<void*>(Paint_nSetStrokeMiter)},
    {"nSetAlpha", "(JI)V", reinterpret_cast<void*>(Paint_nSetAlpha)},
    {"nGetTextScaleX", "(J)F", reinterpret_cast<void*>(Paint_nGetTextScaleX)},
    {"nSetTextScaleX", "(JF)V", reinterpret_cast<void*>(Paint_nSetTextScaleX)},
    {"nGetTextSkewX", "(J)F", reinterpret_cast<void*>(Paint_nGetTextSkewX)},
    {"nSetTextSkewX", "(JF)V", reinterpret_cast<void*>(Paint_nSetTextSkewX)},
    {"nSetTypeface", "(JJ)V", reinterpret_cast<void*>(Paint_nSetTypeface)},
    {"nGetTextAlign", "(J)I", reinterpret_cast<void*>(Paint_nGetTextAlign)},
    {"nSetTextAlign", "(JI)V", reinterpret_cast<void*>(Paint_nSetTextAlign)},
    {"nGetLetterSpacing", "(J)F",
     reinterpret_cast<void*>(Paint_nGetLetterSpacing)},
    {"nSetLetterSpacing", "(JF)V",
     reinterpret_cast<void*>(Paint_nSetLetterSpacing)},
    {"nSetColorFilter", "(JJ)J",
     reinterpret_cast<void*>(Paint_nSetColorFilter)},
    {"nSetPathEffect", "(JJ)J", reinterpret_cast<void*>(Paint_nSetPathEffect)},
    {"nSetMaskFilter", "(JJ)J", reinterpret_cast<void*>(Paint_nSetMaskFilter)},
    {"nSetShadowLayer", "(JFFFJJ)V",
     reinterpret_cast<void*>(Paint_nSetShadowLayer)},
    {"nSetDither", "(JZ)V", reinterpret_cast<void*>(Paint_nSetDither)},
    {"nSetLinearText", "(JZ)V", reinterpret_cast<void*>(Paint_nSetLinearText)},
    {"nSetSubpixelText", "(JZ)V",
     reinterpret_cast<void*>(Paint_nSetSubpixelText)},
    {"nSetUnderlineText", "(JZ)V",
     reinterpret_cast<void*>(Paint_nSetUnderlineText)},
    {"nGetHinting", "(J)I", reinterpret_cast<void*>(Paint_nGetHinting)},
    {"nSetHinting", "(JI)V", reinterpret_cast<void*>(Paint_nSetHinting)},
    {"nGetWordSpacing", "(J)F", reinterpret_cast<void*>(Paint_nGetWordSpacing)},
    {"nSetWordSpacing", "(JF)V",
     reinterpret_cast<void*>(Paint_nSetWordSpacing)},
    {"nGetStartHyphenEdit", "(J)I",
     reinterpret_cast<void*>(Paint_nGetStartHyphenEdit)},
    {"nGetEndHyphenEdit", "(J)I",
     reinterpret_cast<void*>(Paint_nGetEndHyphenEdit)},
    {"nSetStartHyphenEdit", "(JI)V",
     reinterpret_cast<void*>(Paint_nSetStartHyphenEdit)},
    {"nSetEndHyphenEdit", "(JI)V",
     reinterpret_cast<void*>(Paint_nSetEndHyphenEdit)},
    {"nSetFontFeatureSettings", "(JLjava/lang/String;)V",
     reinterpret_cast<void*>(Paint_nSetFontFeatureSettings)},
    {"nSetFakeBoldText", "(JZ)V",
     reinterpret_cast<void*>(Paint_nSetFakeBoldText)},
    {"nSetFilterBitmap", "(JZ)V",
     reinterpret_cast<void*>(Paint_nSetFilterBitmap)},
    {"nSetStrikeThruText", "(JZ)V",
     reinterpret_cast<void*>(Paint_nSetStrikeThruText)},
    {"nIsElegantTextHeight", "(J)Z",
     reinterpret_cast<void*>(Paint_nIsElegantTextHeight)},
    {"nSetElegantTextHeight", "(JZ)V",
     reinterpret_cast<void*>(Paint_nSetElegantTextHeight)},
    {"nHasShadowLayer", "(J)Z", reinterpret_cast<void*>(Paint_nHasShadowLayer)},
    {"nAscent", "(J)F", reinterpret_cast<void*>(Paint_nAscent)},
    {"nDescent", "(J)F", reinterpret_cast<void*>(Paint_nDescent)},
    {"nGetUnderlinePosition", "(J)F",
     reinterpret_cast<void*>(Paint_nGetUnderlinePosition)},
    {"nGetUnderlineThickness", "(J)F",
     reinterpret_cast<void*>(Paint_nGetUnderlineThickness)},
    {"nGetStrikeThruPosition", "(J)F",
     reinterpret_cast<void*>(Paint_nGetStrikeThruPosition)},
    {"nGetStrikeThruThickness", "(J)F",
     reinterpret_cast<void*>(Paint_nGetStrikeThruThickness)},
    {"nEqualsForTextMeasurement", "(JJ)Z",
     reinterpret_cast<void*>(Paint_nEqualsForTextMeasurement)},
    {"nGetFillPath", "(JJJ)Z", reinterpret_cast<void*>(Paint_nGetFillPath)},
    {"nGetFontMetrics", "(JLandroid/graphics/Paint$FontMetrics;)F",
     reinterpret_cast<void*>(Paint_nGetFontMetrics)},
    {"nHasGlyph", "(JILjava/lang/String;)Z",
     reinterpret_cast<void*>(Paint_nHasGlyph)},
    {"nGetRunAdvance", "(J[CIIIIZI)F",
     reinterpret_cast<void*>(Paint_nGetRunAdvance)},
    {"nGetOffsetForAdvance", "(J[CIIIIZF)I",
     reinterpret_cast<void*>(Paint_nGetOffsetForAdvance)},
    {"nGetFontMetricsIntForText",
     "(J[CIIIIZLandroid/graphics/Paint$FontMetricsInt;)V",
     reinterpret_cast<void*>(Paint_nGetFontMetricsIntForTextChars)},
    {"nGetFontMetricsIntForText",
     "(JLjava/lang/String;IIIIZLandroid/graphics/Paint$FontMetricsInt;)V",
     reinterpret_cast<void*>(Paint_nGetFontMetricsIntForTextString)},
    {"nGetCharArrayBounds", "(J[CIIILandroid/graphics/Rect;)V",
     reinterpret_cast<void*>(Paint_nGetCharArrayBounds)},
    {"nGetTextRunCursor", "(J[CIIIII)I",
     reinterpret_cast<void*>(Paint_nGetTextRunCursorChars)},
    {"nGetTextRunCursor", "(JLjava/lang/String;IIIII)I",
     reinterpret_cast<void*>(Paint_nGetTextRunCursorString)},
    {"nBreakText", "(J[CIIFI[F)I",
     reinterpret_cast<void*>(Paint_nBreakTextChars)},
    {"nBreakText", "(JLjava/lang/String;ZFI[F)I",
     reinterpret_cast<void*>(Paint_nBreakTextString)},
    {"nGetNativeFinalizer", "()J",
     reinterpret_cast<void*>(Paint_nGetNativeFinalizer)},
    {"nSetColor", "(JI)V", reinterpret_cast<void*>(Paint_nSetColor)},
    {"nSetColor", "(JJJ)V", reinterpret_cast<void*>(Paint_nSetColorLong)},
    {"nReset", "(J)V", reinterpret_cast<void*>(Paint_nReset)},
    {"nSetFlags", "(JI)V", reinterpret_cast<void*>(Paint_nSetFlags)},
    {"nGetFlags", "(J)I", reinterpret_cast<void*>(Paint_nGetFlags)},
    {"nSetTextLocales", "(JLjava/lang/String;)I",
     reinterpret_cast<void*>(Paint_nSetTextLocales)},
    {"nSetTextLocalesByMinikinLocaleListId", "(JI)V",
     reinterpret_cast<void*>(Paint_nSetTextLocalesByMinikinLocaleListId)},
    {"nSetStyle", "(JI)V", reinterpret_cast<void*>(Paint_nSetStyle)},
    {"nSetXfermode", "(JI)V", reinterpret_cast<void*>(Paint_nSetXfermode)},
    {"nSetStrokeWidth", "(JF)V",
     reinterpret_cast<void*>(Paint_nSetStrokeWidth)},
    {"nSetStrokeCap", "(JI)V", reinterpret_cast<void*>(Paint_nSetStrokeCap)},
    {"nSetAntiAlias", "(JZ)V", reinterpret_cast<void*>(Paint_nSetAntiAlias)},
    {"nSetTextSize", "(JF)V", reinterpret_cast<void*>(Paint_nSetTextSize)},
    {"nSetShader", "(JJ)J", reinterpret_cast<void*>(Paint_nSetShader)},
    {"nGetFontMetricsInt", "(JLandroid/graphics/Paint$FontMetricsInt;)I",
     reinterpret_cast<void*>(Paint_nGetFontMetricsInt)},
    {"nGetTextAdvances", "(JLjava/lang/String;IIIII[FI)F",
     reinterpret_cast<void*>(Paint_nGetTextAdvances)},
    {"nGetTextAdvances", "(J[CIIIII[FI)F",
     reinterpret_cast<void*>(Paint_nGetTextAdvancesChars)},
    {"nGetStringBounds", "(JLjava/lang/String;IIILandroid/graphics/Rect;)V",
     reinterpret_cast<void*>(Paint_nGetStringBounds)},
    {"nGetTextPath", "(JILjava/lang/String;IIFFJ)V",
     reinterpret_cast<void*>(Paint_nGetTextPath)},
    {"nGetTextPath", "(JI[CIIFFJ)V",
     reinterpret_cast<void*>(Paint_nGetTextPathChars)},
};
const JNINativeMethod kShader[] = {
    {"nativeGetFinalizer", "()J",
     reinterpret_cast<void*>(Shader_nativeGetFinalizer)},
};
const JNINativeMethod kLinearGradient[] = {
    {"nativeCreate", "(JFFFF[J[FIJ)J",
     reinterpret_cast<void*>(LinearGradient_nativeCreate)},
};
const JNINativeMethod kRadialGradient[] = {
    {"nativeCreate", "(JFFFFFF[J[FIJ)J",
     reinterpret_cast<void*>(RadialGradient_nativeCreate)},
};
const JNINativeMethod kSweepGradient[] = {
    {"nativeCreate", "(JFF[J[FJ)J",
     reinterpret_cast<void*>(SweepGradient_nativeCreate)},
};
const JNINativeMethod kComposeShader[] = {
    {"nativeCreate", "(JJJI)J",
     reinterpret_cast<void*>(ComposeShader_nativeCreate)},
};
const JNINativeMethod kBitmapShader[] = {
    {"nativeCreate", "(JJIIZZ)J",
     reinterpret_cast<void*>(BitmapShader_nativeCreate)},
};
const JNINativeMethod kBlurMaskFilter[] = {
    {"nativeConstructor", "(FI)J",
     reinterpret_cast<void*>(BlurMaskFilter_nativeConstructor)},
};
const JNINativeMethod kEmbossMaskFilter[] = {
    {"nativeConstructor", "([FFFF)J",
     reinterpret_cast<void*>(EmbossMaskFilter_nativeConstructor)},
};
const JNINativeMethod kMaskFilter[] = {
    {"nativeDestructor", "(J)V",
     reinterpret_cast<void*>(MaskFilter_nativeDestructor)},
};
#define RNM(name, sig, fn) {name, sig, reinterpret_cast<void*>(fn)}
const JNINativeMethod kRenderNode[] = {
    // normal (env, jclass)
    RNM("nCreate", "(Ljava/lang/String;)J", RenderNode_nCreate),
    RNM("nGetNativeFinalizer", "()J", RenderNode_nGetNativeFinalizer),
    RNM("nOutput", "(J)V", RenderNode_nOutput),
    RNM("nGetUsageSize", "(J)I", RenderNode_nGetUsageSize),
    RNM("nGetAllocatedSize", "(J)I", RenderNode_nGetAllocatedSize),
    RNM("nRequestPositionUpdates",
        "(JLjava/lang/ref/WeakReference;)V",
        RenderNode_nRequestPositionUpdates),
    RNM("nAddAnimator", "(JJ)V", RenderNode_nAddAnimator),
    RNM("nEndAllAnimators", "(J)V", RenderNode_nEndAllAnimators),
    RNM("nForceEndAnimators", "(J)V", RenderNode_nForceEndAnimators),
    // @CriticalNative (handle-only)
    RNM("nDiscardDisplayList", "(J)V", RenderNode_nDiscardDisplayList),
    RNM("nIsValid", "(J)Z", RenderNode_nIsValid),
    RNM("nGetTransformMatrix", "(JJ)V", RenderNode_nGetTransformMatrix),
    RNM("nGetInverseTransformMatrix",
        "(JJ)V",
        RenderNode_nGetInverseTransformMatrix),
    RNM("nHasIdentityMatrix", "(J)Z", RenderNode_nHasIdentityMatrix),
    RNM("nOffsetTopAndBottom", "(JI)Z", RenderNode_nOffsetTopAndBottom),
    RNM("nOffsetLeftAndRight", "(JI)Z", RenderNode_nOffsetLeftAndRight),
    RNM("nSetLeftTopRightBottom",
        "(JIIII)Z",
        RenderNode_nSetLeftTopRightBottom),
    RNM("nSetLeft", "(JI)Z", RenderNode_nSetLeft),
    RNM("nSetTop", "(JI)Z", RenderNode_nSetTop),
    RNM("nSetRight", "(JI)Z", RenderNode_nSetRight),
    RNM("nSetBottom", "(JI)Z", RenderNode_nSetBottom),
    RNM("nGetLeft", "(J)I", RenderNode_nGetLeft),
    RNM("nGetTop", "(J)I", RenderNode_nGetTop),
    RNM("nGetRight", "(J)I", RenderNode_nGetRight),
    RNM("nGetBottom", "(J)I", RenderNode_nGetBottom),
    RNM("nSetCameraDistance", "(JF)Z", RenderNode_nSetCameraDistance),
    RNM("nSetPivotY", "(JF)Z", RenderNode_nSetPivotY),
    RNM("nSetPivotX", "(JF)Z", RenderNode_nSetPivotX),
    RNM("nResetPivot", "(J)Z", RenderNode_nResetPivot),
    RNM("nSetLayerType", "(JI)Z", RenderNode_nSetLayerType),
    RNM("nGetLayerType", "(J)I", RenderNode_nGetLayerType),
    RNM("nSetLayerPaint", "(JJ)Z", RenderNode_nSetLayerPaint),
    RNM("nSetClipToBounds", "(JZ)Z", RenderNode_nSetClipToBounds),
    RNM("nGetClipToBounds", "(J)Z", RenderNode_nGetClipToBounds),
    RNM("nSetClipBounds", "(JIIII)Z", RenderNode_nSetClipBounds),
    RNM("nSetClipBoundsEmpty", "(J)Z", RenderNode_nSetClipBoundsEmpty),
    RNM("nSetProjectBackwards", "(JZ)Z", RenderNode_nSetProjectBackwards),
    RNM("nSetProjectionReceiver", "(JZ)Z", RenderNode_nSetProjectionReceiver),
    RNM("nSetOutlineRoundRect", "(JIIIIFF)Z", RenderNode_nSetOutlineRoundRect),
    RNM("nSetOutlinePath", "(JJF)Z", RenderNode_nSetOutlinePath),
    RNM("nSetOutlineEmpty", "(J)Z", RenderNode_nSetOutlineEmpty),
    RNM("nSetOutlineNone", "(J)Z", RenderNode_nSetOutlineNone),
    RNM("nClearStretch", "(J)Z", RenderNode_nClearStretch),
    RNM("nStretch", "(JFFFF)Z", RenderNode_nStretch),
    RNM("nHasShadow", "(J)Z", RenderNode_nHasShadow),
    RNM("nSetSpotShadowColor", "(JI)Z", RenderNode_nSetSpotShadowColor),
    RNM("nSetAmbientShadowColor", "(JI)Z", RenderNode_nSetAmbientShadowColor),
    RNM("nGetSpotShadowColor", "(J)I", RenderNode_nGetSpotShadowColor),
    RNM("nGetAmbientShadowColor", "(J)I", RenderNode_nGetAmbientShadowColor),
    RNM("nSetClipToOutline", "(JZ)Z", RenderNode_nSetClipToOutline),
    RNM("nSetRevealClip", "(JZFFF)Z", RenderNode_nSetRevealClip),
    RNM("nSetAlpha", "(JF)Z", RenderNode_nSetAlpha),
    RNM("nSetRenderEffect", "(JJ)Z", RenderNode_nSetRenderEffect),
    RNM("nSetHasOverlappingRendering",
        "(JZ)Z",
        RenderNode_nSetHasOverlappingRendering),
    RNM("nSetUsageHint", "(JI)V", RenderNode_nSetUsageHint),
    RNM("nSetElevation", "(JF)Z", RenderNode_nSetElevation),
    RNM("nSetTranslationX", "(JF)Z", RenderNode_nSetTranslationX),
    RNM("nSetTranslationY", "(JF)Z", RenderNode_nSetTranslationY),
    RNM("nSetTranslationZ", "(JF)Z", RenderNode_nSetTranslationZ),
    RNM("nSetRotation", "(JF)Z", RenderNode_nSetRotation),
    RNM("nSetRotationX", "(JF)Z", RenderNode_nSetRotationX),
    RNM("nSetRotationY", "(JF)Z", RenderNode_nSetRotationY),
    RNM("nSetScaleX", "(JF)Z", RenderNode_nSetScaleX),
    RNM("nSetScaleY", "(JF)Z", RenderNode_nSetScaleY),
    RNM("nSetStaticMatrix", "(JJ)Z", RenderNode_nSetStaticMatrix),
    RNM("nSetAnimationMatrix", "(JJ)Z", RenderNode_nSetAnimationMatrix),
    RNM("nHasOverlappingRendering",
        "(J)Z",
        RenderNode_nHasOverlappingRendering),
    RNM("nGetAnimationMatrix", "(JJ)Z", RenderNode_nGetAnimationMatrix),
    RNM("nGetClipToOutline", "(J)Z", RenderNode_nGetClipToOutline),
    RNM("nGetAlpha", "(J)F", RenderNode_nGetAlpha),
    RNM("nGetCameraDistance", "(J)F", RenderNode_nGetCameraDistance),
    RNM("nGetScaleX", "(J)F", RenderNode_nGetScaleX),
    RNM("nGetScaleY", "(J)F", RenderNode_nGetScaleY),
    RNM("nGetElevation", "(J)F", RenderNode_nGetElevation),
    RNM("nGetTranslationX", "(J)F", RenderNode_nGetTranslationX),
    RNM("nGetTranslationY", "(J)F", RenderNode_nGetTranslationY),
    RNM("nGetTranslationZ", "(J)F", RenderNode_nGetTranslationZ),
    RNM("nGetRotation", "(J)F", RenderNode_nGetRotation),
    RNM("nGetRotationX", "(J)F", RenderNode_nGetRotationX),
    RNM("nGetRotationY", "(J)F", RenderNode_nGetRotationY),
    RNM("nIsPivotExplicitlySet", "(J)Z", RenderNode_nIsPivotExplicitlySet),
    RNM("nGetPivotX", "(J)F", RenderNode_nGetPivotX),
    RNM("nGetPivotY", "(J)F", RenderNode_nGetPivotY),
    RNM("nGetWidth", "(J)I", RenderNode_nGetWidth),
    RNM("nGetHeight", "(J)I", RenderNode_nGetHeight),
    RNM("nSetAllowForceDark", "(JZ)Z", RenderNode_nSetAllowForceDark),
    RNM("nGetAllowForceDark", "(J)Z", RenderNode_nGetAllowForceDark),
    RNM("nGetUniqueId", "(J)J", RenderNode_nGetUniqueId),
};
#undef RNM
const JNINativeMethod kColorSpaceRgb[] = {
    {"nativeCreate", "(FFFFFFF[F)J",
     reinterpret_cast<void*>(ColorSpaceRgb_nativeCreate)},
    {"nativeGetNativeFinalizer", "()J",
     reinterpret_cast<void*>(ColorSpaceRgb_nativeGetNativeFinalizer)},
};

const JNINativeMethod kTypeface[] = {
    {"nativeGetReleaseFunc", "()J",
     reinterpret_cast<void*>(Typeface_nativeGetReleaseFunc)},
    {"nativeCreateFromArray", "([JJII)J",
     reinterpret_cast<void*>(Typeface_nativeCreateFromArray)},
    {"nativeCreateFromTypeface", "(JI)J",
     reinterpret_cast<void*>(Typeface_nativeCreateFromTypeface)},
    {"nativeCreateFromTypefaceWithExactStyle", "(JIZ)J",
     reinterpret_cast<void*>(Typeface_nativeCreateFromTypefaceWithExactStyle)},
    {"nativeCreateFromTypefaceWithVariation", "(JLjava/util/List;)J",
     reinterpret_cast<void*>(Typeface_nativeCreateFromTypefaceWithVariation)},
    {"nativeCreateWeightAlias", "(JI)J",
     reinterpret_cast<void*>(Typeface_nativeCreateWeightAlias)},
    {"nativeGetSupportedAxes", "(J)[I",
     reinterpret_cast<void*>(Typeface_nativeGetSupportedAxes)},
    {"nativeSetDefault", "(J)V",
     reinterpret_cast<void*>(Typeface_nativeSetDefault)},
    {"nativeGetStyle", "(J)I",
     reinterpret_cast<void*>(Typeface_nativeGetStyle)},
    {"nativeGetWeight", "(J)I",
     reinterpret_cast<void*>(Typeface_nativeGetWeight)},
    {"nativeGetFamilySize", "(J)I",
     reinterpret_cast<void*>(Typeface_nativeGetFamilySize)},
    {"nativeGetFamily", "(JI)J",
     reinterpret_cast<void*>(Typeface_nativeGetFamily)},
    {"nativeRegisterGenericFamily", "(Ljava/lang/String;J)V",
     reinterpret_cast<void*>(Typeface_nativeRegisterGenericFamily)},
    {"nativeWriteTypefaces", "(Ljava/nio/ByteBuffer;[J)I",
     reinterpret_cast<void*>(Typeface_nativeWriteTypefaces)},
    {"nativeReadTypefaces", "(Ljava/nio/ByteBuffer;)[J",
     reinterpret_cast<void*>(Typeface_nativeReadTypefaces)},
    {"nativeForceSetStaticFinalField",
     "(Ljava/lang/String;Landroid/graphics/Typeface;)V",
     reinterpret_cast<void*>(Typeface_nativeForceSetStaticFinalField)},
    {"nativeAddFontCollections", "(J)V",
     reinterpret_cast<void*>(Typeface_nativeAddFontCollections)},
    {"nativeWarmUpCache", "(Ljava/lang/String;)V",
     reinterpret_cast<void*>(Typeface_nativeWarmUpCache)},
};
const JNINativeMethod kFontBuilder[] = {
    {"nInitBuilder", "()J", reinterpret_cast<void*>(FontBuilder_nInitBuilder)},
    {"nAddAxis", "(JIF)V", reinterpret_cast<void*>(FontBuilder_nAddAxis)},
    {"nBuild",
     "(JLjava/nio/ByteBuffer;Ljava/lang/String;Ljava/lang/String;IZI)J",
     reinterpret_cast<void*>(FontBuilder_nBuild)},
    {"nGetReleaseNativeFont", "()J",
     reinterpret_cast<void*>(FontBuilder_nGetReleaseNativeFont)},
    {"nClone", "(JJIZI)J", reinterpret_cast<void*>(FontBuilder_nClone)},
};
const JNINativeMethod kFontFamilyBuilder[] = {
    {"nInitBuilder", "()J",
     reinterpret_cast<void*>(FontFamilyBuilder_nInitBuilder)},
    {"nAddFont", "(JJ)V", reinterpret_cast<void*>(FontFamilyBuilder_nAddFont)},
    {"nBuild", "(JLjava/lang/String;IZ)J",
     reinterpret_cast<void*>(FontFamilyBuilder_nBuild)},
    {"nGetReleaseNativeFamily", "()J",
     reinterpret_cast<void*>(FontFamilyBuilder_nGetReleaseNativeFamily)},
};
const JNINativeMethod kFontFamily[] = {
    {"nGetFontSize", "(J)I", reinterpret_cast<void*>(FontFamily_nGetFontSize)},
    {"nGetFont", "(JI)J", reinterpret_cast<void*>(FontFamily_nGetFont)},
    {"nGetLangTags", "(J)Ljava/lang/String;",
     reinterpret_cast<void*>(FontFamily_nGetLangTags)},
    {"nGetVariant", "(J)I", reinterpret_cast<void*>(FontFamily_nGetVariant)},
};
const JNINativeMethod kFont[] = {
    {"nGetReleaseNativeFont", "()J",
     reinterpret_cast<void*>(Font_nGetReleaseNativeFont)},
    {"nCloneFont", "(J)J", reinterpret_cast<void*>(Font_nCloneFont)},
    {"nGetPackedStyle", "(J)I", reinterpret_cast<void*>(Font_nGetPackedStyle)},
    {"nGetIndex", "(J)I", reinterpret_cast<void*>(Font_nGetIndex)},
    {"nGetAxisCount", "(J)I", reinterpret_cast<void*>(Font_nGetAxisCount)},
    {"nGetAxisInfo", "(JI)J", reinterpret_cast<void*>(Font_nGetAxisInfo)},
    {"nGetFontPath", "(J)Ljava/lang/String;",
     reinterpret_cast<void*>(Font_nGetFontPath)},
    {"nGetLocaleList", "(J)Ljava/lang/String;",
     reinterpret_cast<void*>(Font_nGetLocaleList)},
    {"nGetSourceId", "(J)I", reinterpret_cast<void*>(Font_nGetSourceId)},
    {"nGetMinikinFontPtr", "(J)J",
     reinterpret_cast<void*>(Font_nGetMinikinFontPtr)},
    {"nGetAvailableFontSet", "()[J",
     reinterpret_cast<void*>(Font_nGetAvailableFontSet)},
    {"nNewByteBuffer", "(J)Ljava/nio/ByteBuffer;",
     reinterpret_cast<void*>(Font_nNewByteBuffer)},
    {"nGetBufferAddress", "(J)J",
     reinterpret_cast<void*>(Font_nGetBufferAddress)},
    {"nGetGlyphBounds", "(JIJLandroid/graphics/RectF;)F",
     reinterpret_cast<void*>(Font_nGetGlyphBounds)},
    {"nGetFontMetrics", "(JJLandroid/graphics/Paint$FontMetrics;)F",
     reinterpret_cast<void*>(Font_nGetFontMetrics)},
};
const JNINativeMethod kRegion[] = {
    {"isEmpty", "()Z", reinterpret_cast<void*>(Region_isEmpty)},
    {"isRect", "()Z", reinterpret_cast<void*>(Region_isRect)},
    {"isComplex", "()Z", reinterpret_cast<void*>(Region_isComplex)},
    {"contains", "(II)Z", reinterpret_cast<void*>(Region_contains)},
    {"quickContains", "(IIII)Z", reinterpret_cast<void*>(Region_quickContains)},
    {"quickReject", "(IIII)Z", reinterpret_cast<void*>(Region_quickRejectRect)},
    {"quickReject", "(Landroid/graphics/Region;)Z",
     reinterpret_cast<void*>(Region_quickRejectRegion)},
    {"translate", "(IILandroid/graphics/Region;)V",
     reinterpret_cast<void*>(Region_translate)},
    {"scale", "(FLandroid/graphics/Region;)V",
     reinterpret_cast<void*>(Region_scale)},
    {"nativeEquals", "(JJ)Z", reinterpret_cast<void*>(Region_nativeEquals)},
    {"nativeConstructor", "()J",
     reinterpret_cast<void*>(Region_nativeConstructor)},
    {"nativeDestructor", "(J)V",
     reinterpret_cast<void*>(Region_nativeDestructor)},
    {"nativeSetRegion", "(JJ)V",
     reinterpret_cast<void*>(Region_nativeSetRegion)},
    {"nativeSetRect", "(JIIII)Z",
     reinterpret_cast<void*>(Region_nativeSetRect)},
    {"nativeSetPath", "(JJJ)Z", reinterpret_cast<void*>(Region_nativeSetPath)},
    {"nativeGetBounds", "(JLandroid/graphics/Rect;)Z",
     reinterpret_cast<void*>(Region_nativeGetBounds)},
    {"nativeGetBoundaryPath", "(JJ)Z",
     reinterpret_cast<void*>(Region_nativeGetBoundaryPath)},
    {"nativeOp", "(JIIIII)Z", reinterpret_cast<void*>(Region_nativeOpIIIII)},
    {"nativeOp", "(JLandroid/graphics/Rect;JI)Z",
     reinterpret_cast<void*>(Region_nativeOpRectRegion)},
    {"nativeOp", "(JJJI)Z",
     reinterpret_cast<void*>(Region_nativeOpRegionRegion)},
    {"nativeCreateFromParcel", "(Landroid/os/Parcel;)J",
     reinterpret_cast<void*>(Region_nativeCreateFromParcel)},
    {"nativeWriteToParcel", "(JLandroid/os/Parcel;)Z",
     reinterpret_cast<void*>(Region_nativeWriteToParcel)},
    {"nativeToString", "(J)Ljava/lang/String;",
     reinterpret_cast<void*>(Region_nativeToString)},
};
const JNINativeMethod kHardwareRenderer[] = {
    {"nCreateHardwareBitmap", "(JII)Landroid/graphics/Bitmap;",
     reinterpret_cast<void*>(HardwareRenderer_nCreateHardwareBitmap)},
    {"nSetRtAnimationsEnabled", "(Z)V",
     reinterpret_cast<void*>(HardwareRenderer_nSetRtAnimationsEnabled)},
    {"nRegisterAnimatingRenderNode", "(JJ)V",
     reinterpret_cast<void*>(HardwareRenderer_nRegisterAnimatingRenderNode)},
    {"nRegisterVectorDrawableAnimator", "(JJ)V",
     reinterpret_cast<void*>(HardwareRenderer_nRegisterVectorDrawableAnimator)},
    // ViewRootImpl.<init> -> HighContrastTextManager sets this (a static debug
    // toggle); no-op.
    {"nSetHighContrastText", "(Z)V",
     reinterpret_cast<void*>(+[](JNIEnv*, jclass, jboolean) {})},
    // TextureView hardware-layer path (see AclTextureLayer):
    // create/update/detach a texture layer.
    {"nCreateTextureLayer", "(J)J",
     reinterpret_cast<void*>(HardwareRenderer_nCreateTextureLayer)},
    {"nBuildLayer", "(JJ)V",
     reinterpret_cast<void*>(HardwareRenderer_nBuildLayer)},
    {"nCopyLayerInto", "(JJJ)Z",
     reinterpret_cast<void*>(HardwareRenderer_nCopyLayerInto)},
    {"nPushLayerUpdate", "(JJ)V",
     reinterpret_cast<void*>(HardwareRenderer_nPushLayerUpdate)},
    {"nCancelLayerUpdate", "(JJ)V",
     reinterpret_cast<void*>(HardwareRenderer_nCancelLayerUpdate)},
    {"nDetachSurfaceTexture", "(JJ)V",
     reinterpret_cast<void*>(HardwareRenderer_nDetachSurfaceTexture)},
};
const JNINativeMethod kSurfaceTexture[] = {
    {"nativeInit", "(ZIZLjava/lang/ref/WeakReference;)V",
     reinterpret_cast<void*>(SurfaceTexture_nativeInit)},
    {"nativeFinalize", "()V",
     reinterpret_cast<void*>(SurfaceTexture_nativeFinalize)},
    {"nativeGetTransformMatrix", "([F)V",
     reinterpret_cast<void*>(SurfaceTexture_nativeGetTransformMatrix)},
    {"nativeGetTimestamp", "()J",
     reinterpret_cast<void*>(SurfaceTexture_nativeGetTimestamp)},
    {"nativeGetDataSpace", "()I",
     reinterpret_cast<void*>(SurfaceTexture_nativeGetDataSpace)},
    {"nativeSetDefaultBufferSize", "(II)V",
     reinterpret_cast<void*>(SurfaceTexture_nativeSetDefaultBufferSize)},
    {"nativeUpdateTexImage", "()V",
     reinterpret_cast<void*>(SurfaceTexture_nativeUpdateTexImage)},
    {"nativeReleaseTexImage", "()V",
     reinterpret_cast<void*>(SurfaceTexture_nativeReleaseTexImage)},
    {"nativeDetachFromGLContext", "()I",
     reinterpret_cast<void*>(SurfaceTexture_nativeDetachFromGLContext)},
    {"nativeAttachToGLContext", "(I)I",
     reinterpret_cast<void*>(SurfaceTexture_nativeAttachToGLContext)},
    {"nativeRelease", "()V",
     reinterpret_cast<void*>(SurfaceTexture_nativeRelease)},
    {"nativeIsReleased", "()Z",
     reinterpret_cast<void*>(SurfaceTexture_nativeIsReleased)},
};
const JNINativeMethod kTextureLayer[] = {
    {"nPrepare", "(JIIZ)Z", reinterpret_cast<void*>(TextureLayer_nPrepare)},
    {"nSetLayerPaint", "(JJ)V",
     reinterpret_cast<void*>(TextureLayer_nSetLayerPaint)},
    {"nSetTransform", "(JJ)V",
     reinterpret_cast<void*>(TextureLayer_nSetTransform)},
    {"nSetSurfaceTexture", "(JLandroid/graphics/SurfaceTexture;)V",
     reinterpret_cast<void*>(TextureLayer_nSetSurfaceTexture)},
    {"nUpdateSurfaceTexture", "(J)V",
     reinterpret_cast<void*>(TextureLayer_nUpdateSurfaceTexture)},
};
const JNINativeMethod kTextureView[] = {
    {"nCreateNativeWindow", "(Landroid/graphics/SurfaceTexture;)V",
     reinterpret_cast<void*>(TextureView_nCreateNativeWindow)},
    {"nDestroyNativeWindow", "()V",
     reinterpret_cast<void*>(TextureView_nDestroyNativeWindow)},
    {"nLockCanvas", "(JLandroid/graphics/Canvas;Landroid/graphics/Rect;)Z",
     reinterpret_cast<void*>(TextureView_nLockCanvas)},
    {"nUnlockCanvasAndPost", "(JLandroid/graphics/Canvas;)V",
     reinterpret_cast<void*>(TextureView_nUnlockCanvasAndPost)},
};
const JNINativeMethod kDisplayEventReceiver[] = {
    {"nativeInit",
     "(Ljava/lang/ref/WeakReference;Landroid/os/MessageQueue;II)J",
     reinterpret_cast<void*>(DisplayEventReceiver_nativeInit)},
    {"nativeDispose", "(J)V",
     reinterpret_cast<void*>(DisplayEventReceiver_nativeDispose)},
    {"nativeScheduleVsync", "(J)V",
     reinterpret_cast<void*>(DisplayEventReceiver_nativeScheduleVsync)},
    {"nativeGetLatestVsyncEventData",
     "(J)Landroid/view/DisplayEventReceiver$VsyncEventData;",
     reinterpret_cast<void*>(
         DisplayEventReceiver_nativeGetLatestVsyncEventData)},
};
const JNINativeMethod kInterpolator[] = {
    {"nativeConstructor", "(II)J",
     reinterpret_cast<void*>(Interpolator_nativeConstructor)},
    {"nativeDestructor", "(J)V",
     reinterpret_cast<void*>(Interpolator_nativeDestructor)},
    {"nativeReset", "(JII)V",
     reinterpret_cast<void*>(Interpolator_nativeReset)},
    {"nativeSetKeyFrame", "(JII[F[F)V",
     reinterpret_cast<void*>(Interpolator_nativeSetKeyFrame)},
    {"nativeSetRepeatMirror", "(JFZ)V",
     reinterpret_cast<void*>(Interpolator_nativeSetRepeatMirror)},
    {"nativeTimeToValues", "(JI[F)I",
     reinterpret_cast<void*>(Interpolator_nativeTimeToValues)},
};
const JNINativeMethod kVirtualRefBasePtr[] = {
    {"nIncStrong", "(J)V",
     reinterpret_cast<void*>(VirtualRefBasePtr_nIncStrong)},
    {"nDecStrong", "(J)V",
     reinterpret_cast<void*>(VirtualRefBasePtr_nDecStrong)},
};
const JNINativeMethod kPathParser[] = {
    {"nParseStringForPath", "(JLjava/lang/String;I)V",
     reinterpret_cast<void*>(PathParser_nParseStringForPath)},
    {"nCreatePathDataFromString", "(Ljava/lang/String;I)J",
     reinterpret_cast<void*>(PathData_nCreateFromString)},
    {"nCreatePathFromPathData", "(JJ)V",
     reinterpret_cast<void*>(PathData_nCreatePathFromData)},
    {"nCreateEmptyPathData", "()J",
     reinterpret_cast<void*>(PathData_nCreateEmpty)},
    {"nCreatePathData", "(J)J", reinterpret_cast<void*>(PathData_nCreateCopy)},
    {"nInterpolatePathData", "(JJJF)Z",
     reinterpret_cast<void*>(PathData_nInterpolate)},
    {"nFinalize", "(J)V", reinterpret_cast<void*>(PathData_nFinalize)},
    {"nCanMorph", "(JJ)Z", reinterpret_cast<void*>(PathData_nCanMorph)},
    {"nSetPathData", "(JJ)V", reinterpret_cast<void*>(PathData_nSet)},
};
const JNINativeMethod kVectorDrawable[] = {
    {"nDraw", "(JJJLandroid/graphics/Rect;ZZ)I",
     reinterpret_cast<void*>(VD_nDraw)},
    {"nCreateTree", "(J)J", reinterpret_cast<void*>(VD_nCreateTree)},
    {"nCreateTreeFromCopy", "(JJ)J",
     reinterpret_cast<void*>(VD_nCreateTreeFromCopy)},
    {"nSetRendererViewportSize", "(JFF)V",
     reinterpret_cast<void*>(VD_nSetRendererViewportSize)},
    {"nSetRootAlpha", "(JF)Z", reinterpret_cast<void*>(VD_nSetRootAlpha)},
    {"nGetRootAlpha", "(J)F", reinterpret_cast<void*>(VD_nGetRootAlpha)},
    {"nSetAntiAlias", "(JZ)V", reinterpret_cast<void*>(VD_nSetAntiAlias)},
    {"nSetAllowCaching", "(JZ)V", reinterpret_cast<void*>(VD_nSetAllowCaching)},
    {"nCreateFullPath", "()J", reinterpret_cast<void*>(VD_nCreateFullPath)},
    {"nCreateFullPath", "(J)J",
     reinterpret_cast<void*>(VD_nCreateFullPathCopy)},
    {"nGetFullPathProperties", "(J[BI)Z",
     reinterpret_cast<void*>(VD_nGetFullPathProperties)},
    {"nUpdateFullPathProperties", "(JFIFIFFFFFIII)V",
     reinterpret_cast<void*>(VD_nUpdateFullPathProperties)},
    {"nUpdateFullPathFillGradient", "(JJ)V",
     reinterpret_cast<void*>(VD_nUpdateFullPathFillGradient)},
    {"nUpdateFullPathStrokeGradient", "(JJ)V",
     reinterpret_cast<void*>(VD_nUpdateFullPathStrokeGradient)},
    {"nCreateClipPath", "()J", reinterpret_cast<void*>(VD_nCreateClipPath)},
    {"nCreateClipPath", "(J)J",
     reinterpret_cast<void*>(VD_nCreateClipPathCopy)},
    {"nCreateGroup", "()J", reinterpret_cast<void*>(VD_nCreateGroup)},
    {"nCreateGroup", "(J)J", reinterpret_cast<void*>(VD_nCreateGroupCopy)},
    {"nSetName", "(JLjava/lang/String;)V",
     reinterpret_cast<void*>(VD_nSetName)},
    {"nGetGroupProperties", "(J[FI)Z",
     reinterpret_cast<void*>(VD_nGetGroupProperties)},
    {"nUpdateGroupProperties", "(JFFFFFFF)V",
     reinterpret_cast<void*>(VD_nUpdateGroupProperties)},
    {"nAddChild", "(JJ)V", reinterpret_cast<void*>(VD_nAddChild)},
    {"nSetPathString", "(JLjava/lang/String;I)V",
     reinterpret_cast<void*>(VD_nSetPathString)},
    {"nSetPathData", "(JJ)V", reinterpret_cast<void*>(VD_nSetPathData)},
    {"nGetRotation", "(J)F", reinterpret_cast<void*>(VD_nGetRotation)},
    {"nSetRotation", "(JF)V", reinterpret_cast<void*>(VD_nSetRotation)},
    {"nGetPivotX", "(J)F", reinterpret_cast<void*>(VD_nGetPivotX)},
    {"nSetPivotX", "(JF)V", reinterpret_cast<void*>(VD_nSetPivotX)},
    {"nGetPivotY", "(J)F", reinterpret_cast<void*>(VD_nGetPivotY)},
    {"nSetPivotY", "(JF)V", reinterpret_cast<void*>(VD_nSetPivotY)},
    {"nGetScaleX", "(J)F", reinterpret_cast<void*>(VD_nGetScaleX)},
    {"nSetScaleX", "(JF)V", reinterpret_cast<void*>(VD_nSetScaleX)},
    {"nGetScaleY", "(J)F", reinterpret_cast<void*>(VD_nGetScaleY)},
    {"nSetScaleY", "(JF)V", reinterpret_cast<void*>(VD_nSetScaleY)},
    {"nGetTranslateX", "(J)F", reinterpret_cast<void*>(VD_nGetTranslateX)},
    {"nSetTranslateX", "(JF)V", reinterpret_cast<void*>(VD_nSetTranslateX)},
    {"nGetTranslateY", "(J)F", reinterpret_cast<void*>(VD_nGetTranslateY)},
    {"nSetTranslateY", "(JF)V", reinterpret_cast<void*>(VD_nSetTranslateY)},
    {"nGetStrokeWidth", "(J)F", reinterpret_cast<void*>(VD_nGetStrokeWidth)},
    {"nSetStrokeWidth", "(JF)V", reinterpret_cast<void*>(VD_nSetStrokeWidth)},
    {"nGetStrokeColor", "(J)I", reinterpret_cast<void*>(VD_nGetStrokeColor)},
    {"nSetStrokeColor", "(JI)V", reinterpret_cast<void*>(VD_nSetStrokeColor)},
    {"nGetStrokeAlpha", "(J)F", reinterpret_cast<void*>(VD_nGetStrokeAlpha)},
    {"nSetStrokeAlpha", "(JF)V", reinterpret_cast<void*>(VD_nSetStrokeAlpha)},
    {"nGetFillColor", "(J)I", reinterpret_cast<void*>(VD_nGetFillColor)},
    {"nSetFillColor", "(JI)V", reinterpret_cast<void*>(VD_nSetFillColor)},
    {"nGetFillAlpha", "(J)F", reinterpret_cast<void*>(VD_nGetFillAlpha)},
    {"nSetFillAlpha", "(JF)V", reinterpret_cast<void*>(VD_nSetFillAlpha)},
    {"nGetTrimPathStart", "(J)F",
     reinterpret_cast<void*>(VD_nGetTrimPathStart)},
    {"nSetTrimPathStart", "(JF)V",
     reinterpret_cast<void*>(VD_nSetTrimPathStart)},
    {"nGetTrimPathEnd", "(J)F", reinterpret_cast<void*>(VD_nGetTrimPathEnd)},
    {"nSetTrimPathEnd", "(JF)V", reinterpret_cast<void*>(VD_nSetTrimPathEnd)},
    {"nGetTrimPathOffset", "(J)F",
     reinterpret_cast<void*>(VD_nGetTrimPathOffset)},
    {"nSetTrimPathOffset", "(JF)V",
     reinterpret_cast<void*>(VD_nSetTrimPathOffset)},
};

// ── SurfaceControl no-op floor
// ────────────────────────────────────────────────────────────── The host
// libandroid_runtime ships NO SurfaceControl natives (no SurfaceFlinger/gui),
// and android.view.WindowManagerImpl/WindowManagerGlobal are final, so
// Dialog/PopupWindow/Toast unavoidably reach ViewRootImpl.setView ->
// SurfaceControl. Register no-op natives so that path SURVIVES (the view is
// held by WindowManagerGlobal but no real surface is produced); a4l renders
// such secondary windows itself (overlay pass).
// SurfaceControl$Transaction.<clinit> feeds the finalizer into a
// NativeAllocationRegistry, which REQUIRES a non-zero free-function pointer, so
// sc_free is a real function. Native handles are a fixed non-zero sentinel and
// ops are no-ops, so the no-op free is safe (no per-object allocation, no
// aliasing/double-free). Only a curated subset is registered — an unregistered
// native throws UnsatisfiedLinkError only if actually called, so the set is
// grown empirically to whatever setView + the first traversal touch.
int g_sc_dummy = 0;
void sc_free(void*) {}
jlong sc_handle() {
  return reinterpret_cast<jlong>(&g_sc_dummy);
}

jlong SC_nGetNativeTransactionFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&sc_free);
}
jlong SC_nCreateTransaction(JNIEnv*, jclass) {
  return sc_handle();
}
jlong SC_nCreate(JNIEnv*,
                 jclass,
                 jobject,
                 jstring,
                 jint,
                 jint,
                 jint,
                 jint,
                 jlong,
                 jobject) {
  return sc_handle();
}
jlong SC_nReadFromParcel(JNIEnv*, jclass, jobject) {
  return sc_handle();
}
jlong SC_nReadTransactionFromParcel(JNIEnv*, jclass, jobject) {
  return sc_handle();
}
jlong SC_nCopyFromSurfaceControl(JNIEnv*, jclass, jlong) {
  return sc_handle();
}
jlong SC_nMirrorSurface(JNIEnv*, jclass, jlong) {
  return sc_handle();
}
jlong SC_nGetTransactionId(JNIEnv*, jclass, jlong) {
  return 0;
}
void SC_nApplyTransaction(JNIEnv*, jclass, jlong, jboolean) {}
void SC_nMergeTransaction(JNIEnv*, jclass, jlong, jlong) {}
void SC_nClearTransaction(JNIEnv*, jclass, jlong) {}
void SC_nSetAnimationTransaction(JNIEnv*, jclass, jlong) {}
void SC_nWriteToParcel(JNIEnv*, jclass, jlong, jobject) {}
void SC_nWriteTransactionToParcel(JNIEnv*, jclass, jlong, jobject) {}
void SC_nRelease(JNIEnv*, jclass, jlong) {}
void SC_nDisconnect(JNIEnv*, jclass, jlong) {}
void SC_nUpdateDefaultBufferSize(JNIEnv*, jclass, jlong, jint, jint) {}
void SC_nReparent(JNIEnv*, jclass, jlong, jlong, jlong) {}
void SC_nSetLayer(JNIEnv*, jclass, jlong, jlong, jint) {}
void SC_nSetRelativeLayer(JNIEnv*, jclass, jlong, jlong, jlong, jint) {}
void SC_nSetPosition(JNIEnv*, jclass, jlong, jlong, jfloat, jfloat) {}
void SC_nSetScale(JNIEnv*, jclass, jlong, jlong, jfloat, jfloat) {}
void SC_nSetSize(JNIEnv*, jclass, jlong, jlong, jint, jint) {}
void SC_nSetAlpha(JNIEnv*, jclass, jlong, jlong, jfloat) {}
void SC_nSetMatrix(JNIEnv*,
                   jclass,
                   jlong,
                   jlong,
                   jfloat,
                   jfloat,
                   jfloat,
                   jfloat) {}
void SC_nSetFlags(JNIEnv*, jclass, jlong, jlong, jint, jint) {}
void SC_nSetWindowCrop(JNIEnv*, jclass, jlong, jlong, jint, jint, jint, jint) {}
void SC_nSetCornerRadius(JNIEnv*, jclass, jlong, jlong, jfloat) {}
void SC_nSetBackgroundBlurRadius(JNIEnv*, jclass, jlong, jlong, jint) {}
void SC_nSetLayerStack(JNIEnv*, jclass, jlong, jlong, jint) {}
void SC_nSetTransparentRegionHint(JNIEnv*, jclass, jlong, jlong, jobject) {}
void SC_nSetTrustedOverlay(JNIEnv*, jclass, jlong, jlong, jboolean) {}
void SC_nSetGeometry(JNIEnv*, jclass, jlong, jlong, jobject, jobject, jlong) {}
void SC_nSetColor(JNIEnv*, jclass, jlong, jlong, jfloatArray) {}
void SC_nSetColorTransform(JNIEnv*,
                           jclass,
                           jlong,
                           jlong,
                           jfloatArray,
                           jfloatArray) {}
void SC_nSetColorSpaceAgnostic(JNIEnv*, jclass, jlong, jlong, jboolean) {}
void SC_nSetFrameRateSelectionPriority(JNIEnv*, jclass, jlong, jlong, jint) {}
void SC_nSetDropInputMode(JNIEnv*, jclass, jlong, jlong, jint) {}
// A secondary window's real ViewRootImpl.relayoutWindow() calls
// SurfaceControl.setTransformHint during performTraversals
// (Dialog/PopupWindow); a4l composites such windows itself, so no-op it.
void SC_nSetTransformHint(JNIEnv*, jclass, jlong, jint) {}

// android.view.SurfaceSession (ViewRootImpl creates one) — no-op
// create/destroy.
jlong SS_nCreate(JNIEnv*, jclass) {
  return sc_handle();
}
void SS_nDestroy(JNIEnv*, jclass, jlong) {}
const JNINativeMethod kSurfaceSession[] = {
    {"nativeCreate", "()J", reinterpret_cast<void*>(SS_nCreate)},
    {"nativeDestroy", "(J)V", reinterpret_cast<void*>(SS_nDestroy)},
};

const JNINativeMethod kSurfaceControl[] = {
    {"nativeGetNativeTransactionFinalizer", "()J",
     reinterpret_cast<void*>(SC_nGetNativeTransactionFinalizer)},
    {"nativeCreateTransaction", "()J",
     reinterpret_cast<void*>(SC_nCreateTransaction)},
    {"nativeCreate",
     "(Landroid/view/SurfaceSession;Ljava/lang/String;IIIIJLandroid/os/"
     "Parcel;)J",
     reinterpret_cast<void*>(SC_nCreate)},
    {"nativeReadFromParcel", "(Landroid/os/Parcel;)J",
     reinterpret_cast<void*>(SC_nReadFromParcel)},
    {"nativeReadTransactionFromParcel", "(Landroid/os/Parcel;)J",
     reinterpret_cast<void*>(SC_nReadTransactionFromParcel)},
    {"nativeCopyFromSurfaceControl", "(J)J",
     reinterpret_cast<void*>(SC_nCopyFromSurfaceControl)},
    {"nativeMirrorSurface", "(J)J", reinterpret_cast<void*>(SC_nMirrorSurface)},
    {"nativeGetTransactionId", "(J)J",
     reinterpret_cast<void*>(SC_nGetTransactionId)},
    {"nativeApplyTransaction", "(JZ)V",
     reinterpret_cast<void*>(SC_nApplyTransaction)},
    {"nativeMergeTransaction", "(JJ)V",
     reinterpret_cast<void*>(SC_nMergeTransaction)},
    {"nativeClearTransaction", "(J)V",
     reinterpret_cast<void*>(SC_nClearTransaction)},
    {"nativeSetAnimationTransaction", "(J)V",
     reinterpret_cast<void*>(SC_nSetAnimationTransaction)},
    {"nativeWriteToParcel", "(JLandroid/os/Parcel;)V",
     reinterpret_cast<void*>(SC_nWriteToParcel)},
    {"nativeWriteTransactionToParcel", "(JLandroid/os/Parcel;)V",
     reinterpret_cast<void*>(SC_nWriteTransactionToParcel)},
    {"nativeRelease", "(J)V", reinterpret_cast<void*>(SC_nRelease)},
    {"nativeDisconnect", "(J)V", reinterpret_cast<void*>(SC_nDisconnect)},
    {"nativeUpdateDefaultBufferSize", "(JII)V",
     reinterpret_cast<void*>(SC_nUpdateDefaultBufferSize)},
    {"nativeReparent", "(JJJ)V", reinterpret_cast<void*>(SC_nReparent)},
    {"nativeSetLayer", "(JJI)V", reinterpret_cast<void*>(SC_nSetLayer)},
    {"nativeSetRelativeLayer", "(JJJI)V",
     reinterpret_cast<void*>(SC_nSetRelativeLayer)},
    {"nativeSetPosition", "(JJFF)V", reinterpret_cast<void*>(SC_nSetPosition)},
    {"nativeSetScale", "(JJFF)V", reinterpret_cast<void*>(SC_nSetScale)},
    {"nativeSetSize", "(JJII)V", reinterpret_cast<void*>(SC_nSetSize)},
    {"nativeSetAlpha", "(JJF)V", reinterpret_cast<void*>(SC_nSetAlpha)},
    {"nativeSetMatrix", "(JJFFFF)V", reinterpret_cast<void*>(SC_nSetMatrix)},
    {"nativeSetFlags", "(JJII)V", reinterpret_cast<void*>(SC_nSetFlags)},
    {"nativeSetWindowCrop", "(JJIIII)V",
     reinterpret_cast<void*>(SC_nSetWindowCrop)},
    {"nativeSetCornerRadius", "(JJF)V",
     reinterpret_cast<void*>(SC_nSetCornerRadius)},
    {"nativeSetBackgroundBlurRadius", "(JJI)V",
     reinterpret_cast<void*>(SC_nSetBackgroundBlurRadius)},
    {"nativeSetLayerStack", "(JJI)V",
     reinterpret_cast<void*>(SC_nSetLayerStack)},
    {"nativeSetTransparentRegionHint", "(JJLandroid/graphics/Region;)V",
     reinterpret_cast<void*>(SC_nSetTransparentRegionHint)},
    {"nativeSetTrustedOverlay", "(JJZ)V",
     reinterpret_cast<void*>(SC_nSetTrustedOverlay)},
    {"nativeSetGeometry",
     "(JJLandroid/graphics/Rect;Landroid/graphics/Rect;J)V",
     reinterpret_cast<void*>(SC_nSetGeometry)},
    {"nativeSetColor", "(JJ[F)V", reinterpret_cast<void*>(SC_nSetColor)},
    {"nativeSetColorTransform", "(JJ[F[F)V",
     reinterpret_cast<void*>(SC_nSetColorTransform)},
    {"nativeSetColorSpaceAgnostic", "(JJZ)V",
     reinterpret_cast<void*>(SC_nSetColorSpaceAgnostic)},
    {"nativeSetFrameRateSelectionPriority", "(JJI)V",
     reinterpret_cast<void*>(SC_nSetFrameRateSelectionPriority)},
    {"nativeSetDropInputMode", "(JJI)V",
     reinterpret_cast<void*>(SC_nSetDropInputMode)},
    {"nativeSetTransformHint", "(JI)V",
     reinterpret_cast<void*>(SC_nSetTransformHint)},
};

// ── android.graphics.RenderEffect (RenderNode.setRenderEffect / Compose
// Modifier.blur) ────────── Each factory builds an SkImageFilter (mirroring
// AOSP hwui jni/RenderEffect.cpp) and returns the raw pointer; ownership
// transfers to Java via nativeGetFinalizer (SkSafeUnref). setRenderEffect
// stashes it on the node and the walk composites the node's content through it.
// Each factory returns an effect: RenderEffect's constructor registers the
// pointer with a NativeAllocationRegistry, which throws on 0 ("nativePtr is
// null"), so where one cannot be made (an AGSL program this Skia does not
// compile) the effect is one that passes its input through.
float blur_radius_to_sigma(float r) {
  return r > 0.0f ? 0.57735f * r + 0.5f : 0.0f;
}  // Skia BLUR_SIGMA_SCALE
void free_image_filter(void* p) {
  SkSafeUnref(reinterpret_cast<SkImageFilter*>(p));
}

jlong RenderEffect_nGetFinalizer(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&free_image_filter);
}
jlong RenderEffect_nCreateBlur(JNIEnv*,
                               jclass,
                               jfloat rx,
                               jfloat ry,
                               jlong input,
                               jint edge) {
  auto* in = reinterpret_cast<SkImageFilter*>(input);
  sk_sp<SkImageFilter> f = SkImageFilters::Blur(
      blur_radius_to_sigma(rx), blur_radius_to_sigma(ry),
      static_cast<SkTileMode>(edge), sk_ref_sp(in), nullptr);
  return reinterpret_cast<jlong>(f.release());
}
jlong RenderEffect_nCreateOffset(JNIEnv*,
                                 jclass,
                                 jfloat ox,
                                 jfloat oy,
                                 jlong input) {
  auto* in = reinterpret_cast<SkImageFilter*>(input);
  sk_sp<SkImageFilter> f = SkImageFilters::Offset(ox, oy, sk_ref_sp(in));
  return reinterpret_cast<jlong>(f.release());
}
jlong RenderEffect_nCreateColorFilter(JNIEnv*, jclass, jlong cf, jlong input) {
  auto* colorFilter = reinterpret_cast<SkColorFilter*>(cf);
  auto* in = reinterpret_cast<SkImageFilter*>(input);
  sk_sp<SkImageFilter> f = SkImageFilters::ColorFilter(sk_ref_sp(colorFilter),
                                                       sk_ref_sp(in), nullptr);
  return reinterpret_cast<jlong>(f.release());
}
jlong RenderEffect_nCreateChain(JNIEnv*, jclass, jlong outer, jlong inner) {
  auto* o = reinterpret_cast<SkImageFilter*>(outer);
  auto* i = reinterpret_cast<SkImageFilter*>(inner);
  sk_sp<SkImageFilter> f = SkImageFilters::Compose(sk_ref_sp(o), sk_ref_sp(i));
  return reinterpret_cast<jlong>(f.release());
}
// An effect that passes its input through: for a factory that cannot make the
// one asked for.
jlong pass_through(sk_sp<SkImageFilter> input = nullptr) {
  return reinterpret_cast<jlong>(
      SkImageFilters::Offset(0, 0, std::move(input)).release());
}
jlong RenderEffect_nCreateBitmap(JNIEnv*,
                                 jclass,
                                 jlong bitmapHandle,
                                 jfloat srcLeft,
                                 jfloat srcTop,
                                 jfloat srcRight,
                                 jfloat srcBottom,
                                 jfloat dstLeft,
                                 jfloat dstTop,
                                 jfloat dstRight,
                                 jfloat dstBottom) {
  auto* b = reinterpret_cast<AclBitmap*>(bitmapHandle);
  sk_sp<SkImage> image = b != nullptr ? b->bitmap.asImage() : nullptr;
  if (image == nullptr)
    return pass_through();
  sk_sp<SkImageFilter> f = SkImageFilters::Image(
      std::move(image), SkRect::MakeLTRB(srcLeft, srcTop, srcRight, srcBottom),
      SkRect::MakeLTRB(dstLeft, dstTop, dstRight, dstBottom),
      SkSamplingOptions(SkFilterMode::kLinear));
  return reinterpret_cast<jlong>(f.release());
}
jlong RenderEffect_nCreateBlend(JNIEnv*,
                                jclass,
                                jlong dst,
                                jlong src,
                                jint mode) {
  sk_sp<SkImageFilter> f =
      SkImageFilters::Blend(static_cast<SkBlendMode>(mode),
                            sk_ref_sp(reinterpret_cast<SkImageFilter*>(dst)),
                            sk_ref_sp(reinterpret_cast<SkImageFilter*>(src)));
  return reinterpret_cast<jlong>(f.release());
}
jlong RenderEffect_nCreateShader(JNIEnv*, jclass, jlong shader) {
  auto* sh = reinterpret_cast<SkShader*>(shader);
  if (sh == nullptr)
    return pass_through();
  sk_sp<SkImageFilter> f = SkImageFilters::Shader(sk_ref_sp(sh));
  return reinterpret_cast<jlong>(f.release());
}
// The builder is a4l's AclRuntimeShaderBuilder (RuntimeShader_nCreateBuilder),
// whose Skia builder is null where the AGSL did not compile. The child the app
// names is the shader the node's content is bound to; Android throws
// IllegalArgumentException where the program has no such child.
jlong RenderEffect_nCreateRuntimeShader(JNIEnv* env,
                                        jclass,
                                        jlong builderPtr,
                                        jstring childName) {
  auto* b = reinterpret_cast<AclRuntimeShaderBuilder*>(builderPtr);
  if (b == nullptr || b->builder == nullptr || childName == nullptr)
    return pass_through();
  const char* name = env->GetStringUTFChars(childName, nullptr);
  if (name == nullptr)
    return pass_through();
  if (b->builder->child(name).fChild == nullptr) {
    const std::string what =
        std::string("unable to find a uniform with the name '") + name +
        "' of the correct type defined by the provided RuntimeShader";
    env->ReleaseStringUTFChars(childName, name);
    if (jclass iae = env->FindClass("java/lang/IllegalArgumentException"))
      env->ThrowNew(iae, what.c_str());
    return 0;
  }
  sk_sp<SkImageFilter> f =
      SkImageFilters::RuntimeShader(*b->builder, name, nullptr);
  env->ReleaseStringUTFChars(childName, name);
  return f != nullptr ? reinterpret_cast<jlong>(f.release()) : pass_through();
}

// ── Picture
// ─────────────────────────────────────────────────────────────────
// android.graphics.Picture: a recording of draw calls, played back with
// Canvas.drawPicture or Picture.draw. A view's snapshot is taken this way: an
// androidx transition draws the view into a Picture, and Spotify 9 does so as
// a page with a video opens. Unbound, `new Picture()` threw
// UnsatisfiedLinkError from the pre-draw listener that starts the transition,
// the transition never ran, and the page stayed on its first, dark, frame.
// The stream forms (createFromStream, writeToStream) are not here.
struct AclPicture {
  sk_sp<SkPicture> picture;                     // the last recording ended
  std::shared_ptr<PictureRecording> recording;  // one that is open
  int width = 0;
  int height = 0;
  void end() {
    if (!recording)
      return;
    picture = recording->recorder.finishRecordingAsPicture();
    recording->open = nullptr;
    recording->ended = std::make_unique<SkNoDrawCanvas>(width, height);
    recording.reset();
  }
};
inline AclPicture* picture_of(jlong h) {
  return reinterpret_cast<AclPicture*>(h);
}
// new Picture() and new Picture(src): a copy has src's size and what src has
// recorded and ended; a recording src has open is not copied.
jlong Picture_nConstructor(JNIEnv*, jclass, jlong src) {
  auto* p = new AclPicture();
  if (const AclPicture* s = picture_of(src)) {
    p->picture = s->picture;  // an SkPicture does not change: shared
    p->width = s->width;
    p->height = s->height;
  }
  return reinterpret_cast<jlong>(p);
}
jint Picture_nGetWidth(JNIEnv*, jclass, jlong h) {
  const AclPicture* p = picture_of(h);
  return p != nullptr ? p->width : 0;
}
jint Picture_nGetHeight(JNIEnv*, jclass, jlong h) {
  const AclPicture* p = picture_of(h);
  return p != nullptr ? p->height : 0;
}
// A new recording replaces what was recorded before. The Canvas handed out is
// a software Canvas's handle whose draws go to the recording.
jlong Picture_nBeginRecording(JNIEnv*, jclass, jlong h, jint w, jint height) {
  AclPicture* p = picture_of(h);
  if (p == nullptr)
    return 0;
  p->end();
  p->picture.reset();
  p->width = w;
  p->height = height;
  auto rec = std::make_shared<PictureRecording>();
  rec->open =
      rec->recorder.beginRecording(SkIntToScalar(w), SkIntToScalar(height));
  p->recording = rec;
  auto* rc = new AclRasterCanvas();
  rc->picture = std::move(rec);
  return reinterpret_cast<jlong>(rc) | kRasterTag;
}
void Picture_nEndRecording(JNIEnv*, jclass, jlong h) {
  if (AclPicture* p = picture_of(h))
    p->end();
}
// A recording still open is ended first, as Android does.
void Picture_nDraw(JNIEnv*, jclass, jlong canvas, jlong h) {
  AclPicture* p = picture_of(h);
  SkCanvas* c = canvas_sk(canvas);
  if (p == nullptr || c == nullptr)
    return;
  p->end();
  if (p->picture)
    c->drawPicture(p->picture);
}
void Picture_nDestructor(JNIEnv*, jclass, jlong h) {
  delete picture_of(h);
}
const JNINativeMethod kPicture[] = {
    {"nativeConstructor", "(J)J",
     reinterpret_cast<void*>(Picture_nConstructor)},
    {"nativeGetWidth", "(J)I", reinterpret_cast<void*>(Picture_nGetWidth)},
    {"nativeGetHeight", "(J)I", reinterpret_cast<void*>(Picture_nGetHeight)},
    {"nativeBeginRecording", "(JII)J",
     reinterpret_cast<void*>(Picture_nBeginRecording)},
    {"nativeEndRecording", "(J)V",
     reinterpret_cast<void*>(Picture_nEndRecording)},
    {"nativeDraw", "(JJ)V", reinterpret_cast<void*>(Picture_nDraw)},
    {"nativeDestructor", "(J)V", reinterpret_cast<void*>(Picture_nDestructor)},
};

const JNINativeMethod kRenderEffect[] = {
    {"nativeGetFinalizer", "()J",
     reinterpret_cast<void*>(RenderEffect_nGetFinalizer)},
    {"nativeCreateOffsetEffect", "(FFJ)J",
     reinterpret_cast<void*>(RenderEffect_nCreateOffset)},
    {"nativeCreateBlurEffect", "(FFJI)J",
     reinterpret_cast<void*>(RenderEffect_nCreateBlur)},
    {"nativeCreateBitmapEffect", "(JFFFFFFFF)J",
     reinterpret_cast<void*>(RenderEffect_nCreateBitmap)},
    {"nativeCreateColorFilterEffect", "(JJ)J",
     reinterpret_cast<void*>(RenderEffect_nCreateColorFilter)},
    {"nativeCreateBlendModeEffect", "(JJI)J",
     reinterpret_cast<void*>(RenderEffect_nCreateBlend)},
    {"nativeCreateChainEffect", "(JJ)J",
     reinterpret_cast<void*>(RenderEffect_nCreateChain)},
    {"nativeCreateShaderEffect", "(J)J",
     reinterpret_cast<void*>(RenderEffect_nCreateShader)},
    {"nativeCreateRuntimeShaderEffect", "(JLjava/lang/String;)J",
     reinterpret_cast<void*>(RenderEffect_nCreateRuntimeShader)},
};

bool reg(JNIEnv* env, const char* cls, const JNINativeMethod* m, jint n) {
  jclass c = env->FindClass(cls);
  if (c == nullptr) {
    env->ExceptionClear();
    return false;
  }
  const bool ok = env->RegisterNatives(c, m, n) == JNI_OK;
  if (!ok)
    env->ExceptionClear();
  return ok;
}

}  // namespace

// S3b: read a rendered Bitmap's pixels (by its native handle) into `dst` as
// 0xAARRGGBB (kBGRA_8888 on little-endian — the gfx::Surface / dma-buf
// convention). a4l dlsyms this to get the app's android.graphics render output
// onto the Wayland present path.
extern "C" bool acl_read_bitmap(long handle, std::uint32_t* dst, int w, int h) {
  auto* b = reinterpret_cast<AclBitmap*>(handle);
  if (b == nullptr || dst == nullptr)
    return false;
  const SkImageInfo info =
      SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kUnpremul_SkAlphaType,
                        SkColorSpace::MakeSRGB());
  return b->bitmap.readPixels(info, dst, static_cast<std::size_t>(w) * 4, 0, 0);
}

// The same Bitmap's pixels as it stores them: nothing converted but the byte
// order, so a premultiplied color stays so. For a caller on Android that is
// handed the pixel memory itself, as GLUtils is. Rows are packed. Returns the
// bytes of one pixel: 4 for RGBA_8888, 2 for RGB_565, 1 for ALPHA_8, and 0
// where there are no pixels to read or `size` is too small. With a null `dst`
// nothing is read.
extern "C" int acl_read_bitmap_stored(long handle,
                                      void* dst,
                                      std::size_t size) {
  auto* b = reinterpret_cast<AclBitmap*>(handle);
  if (b == nullptr || b->bitmap.empty())
    return 0;
  const SkColorType stored = b->bitmap.colorType();
  const SkColorType ct =
      stored == kAlpha_8_SkColorType || stored == kRGB_565_SkColorType
          ? stored
          : kRGBA_8888_SkColorType;
  const SkImageInfo info = b->bitmap.info().makeColorType(ct);
  if (dst == nullptr)
    return info.bytesPerPixel();
  if (size < info.computeMinByteSize() ||
      !b->bitmap.readPixels(info, dst, info.minRowBytes(), 0, 0))
    return 0;
  return info.bytesPerPixel();
}

// Profiling: bucket counts of non-optimal paths, for prioritising real
// implementations before the final optimal path. Today: RenderNode shim nodes
// created (ADR-4 hwui-drop).
extern "C" std::uint64_t acl_graphics_profile_rendernodes() {
  return g_rn_nodes.load(std::memory_order_relaxed);
}

// DIAG: total Canvas draw ops issued so far (see g_draw_ops). jvm_vm logs the
// per-frame delta to tell whether Compose content actually paints or the frame
// is blank.
extern "C" std::uint64_t acl_graphics_profile_drawops() {
  return g_draw_ops.load(std::memory_order_relaxed);
}

// What this library was compiled from (the stamp genrule in Android.bp). a4l
// asks for it by name after loading the library. The marker is the same value
// in a form a tool can read out of the file without loading it.
#include "acl_jni_stamp.h"
extern "C" {
__attribute__((
    used,
    visibility("default"))) extern const char acl_graphics_jni_stamp_marker[] =
    "A4L_JNI_STAMP:graphics:" ACL_JNI_STAMP;
__attribute__((visibility("default"))) const char* acl_graphics_jni_stamp() {
  return ACL_JNI_STAMP;
}
}

// a4l calls this after dlopen. Returns JNI_OK when the minimal graphics floor
// is bound.
extern "C" jint register_acl_graphics(JNIEnv* env) {
  acl_register_camera_metadata(env);
  jclass bmp = env->FindClass("android/graphics/Bitmap");
  if (bmp == nullptr) {
    env->ExceptionClear();
    return JNI_ERR;
  }
  g_bitmap_class = static_cast<jclass>(env->NewGlobalRef(bmp));
  g_bitmap_ctor = env->GetMethodID(
      bmp, "<init>", "(JIIIZ[BLandroid/graphics/NinePatch$InsetStruct;)V");
  if (g_bitmap_ctor == nullptr) {
    env->ExceptionClear();
    return JNI_ERR;
  }
  const auto n = [](auto& arr) {
    return static_cast<jint>(sizeof(arr) / sizeof(arr[0]));
  };
  bool ok = true;
  ok = reg(env, "android/graphics/Bitmap", kBitmap, n(kBitmap)) && ok;
  ok = reg(env, "android/graphics/Canvas", kCanvas, n(kCanvas)) && ok;
  // Classic BitmapFactory decode (Glide/Picasso/framework loaders).
  // Best-effort: absent -> downloaded images throw UnsatisfiedLinkError in
  // decode and never appear (F-Droid icons). Not gated on `ok`.
  reg(env, "android/graphics/BitmapFactory", kBitmapFactory, n(kBitmapFactory));
  reg(env, "android/graphics/BitmapRegionDecoder", kBitmapRegionDecoder,
      n(kBitmapRegionDecoder));
  // RenderNode record/replay (Compose). Best-effort: absent -> Compose layers
  // don't replay (blank); present -> Compose renders. Not gated on `ok` so a
  // signature drift never kills the whole floor. A RecordingCanvas draws
  // through BaseRecordingCanvas.nDraw* (its OWN natives, distinct from
  // BaseCanvas) — those share BaseCanvas' signatures/impl, so reuse kBaseCanvas
  // here.
  reg(env, "android/graphics/BaseRecordingCanvas", kBaseCanvas, n(kBaseCanvas));
  reg(env, "android/graphics/BaseRecordingCanvas", kBaseRecordingExtra,
      n(kBaseRecordingExtra));
  reg(env, "android/graphics/RecordingCanvas", kRecordingCanvas,
      n(kRecordingCanvas));
  reg(env, "android/graphics/CanvasProperty", kCanvasProperty,
      n(kCanvasProperty));
  reg(env, "android/graphics/animation/RenderNodeAnimator", kRenderNodeAnimator,
      n(kRenderNodeAnimator));
  reg(env, "android/graphics/DashPathEffect", kDashPathEffect,
      n(kDashPathEffect));
  reg(env, "android/graphics/CornerPathEffect", kCornerPathEffect,
      n(kCornerPathEffect));
  reg(env, "android/graphics/PathEffect", kPathEffect, n(kPathEffect));
  reg(env, "android/graphics/Color", kColor, n(kColor));
  // Text measurement + line breaking (Compose's text layout). Best-effort:
  // without these, LineBreaker/MeasuredText fail to link and Compose text
  // throws mid-measure (blank content).
  reg(env, "android/graphics/text/MeasuredText$Builder", kMeasuredTextBuilder,
      n(kMeasuredTextBuilder));
  reg(env, "android/graphics/text/MeasuredText", kMeasuredText,
      n(kMeasuredText));
  reg(env, "android/graphics/text/LineBreaker", kLineBreaker, n(kLineBreaker));
  // RuntimeShader (AGSL) — Material ripple / custom shaders. Best-effort.
  reg(env, "android/graphics/RuntimeShader", kRuntimeShader, n(kRuntimeShader));
  reg(env, "android/graphics/RenderEffect", kRenderEffect, n(kRenderEffect));
  reg(env, "android/graphics/Picture", kPicture, n(kPicture));
  ok = reg(env, "android/graphics/BaseCanvas", kBaseCanvas, n(kBaseCanvas)) &&
       ok;
  ok = reg(env, "android/graphics/Path", kPath, n(kPath)) && ok;
  // PathMeasure (progress arcs / path-following animations) — a missing
  // native_create blanks the composing screen (forkyz's add-puzzle sub-screen).
  // Best-effort.
  reg(env, "android/graphics/PathMeasure", kPathMeasure, n(kPathMeasure));
  ok = reg(env, "android/graphics/ImageDecoder", kImageDecoder,
           n(kImageDecoder)) &&
       ok;
  ok = reg(env, "android/graphics/NinePatch", kNinePatch, n(kNinePatch)) && ok;
  ok =
      reg(env, "android/graphics/ColorFilter", kColorFilter, n(kColorFilter)) &&
      ok;
  ok = reg(env, "android/graphics/BlendModeColorFilter", kBlendModeColorFilter,
           n(kBlendModeColorFilter)) &&
       ok;
  // PorterDuffColorFilter is the older tint API; its
  // native_CreateBlendModeFilter(color, mode) has the same signature +
  // semantics as BlendModeColorFilter's, so share the impl. Pervasive: Material
  // drawable/icon tinting (e.g. opendrummer's toolbar + vector drawables) goes
  // through it.
  ok = reg(env, "android/graphics/PorterDuffColorFilter", kBlendModeColorFilter,
           n(kBlendModeColorFilter)) &&
       ok;
  ok = reg(env, "android/graphics/LightingColorFilter", kLightingColorFilter,
           n(kLightingColorFilter)) &&
       ok;
  ok = reg(env, "android/graphics/ColorMatrixColorFilter",
           kColorMatrixColorFilter, n(kColorMatrixColorFilter)) &&
       ok;
  ok = reg(env, "android/graphics/animation/NativeInterpolatorFactory",
           kNativeInterpolatorFactory, n(kNativeInterpolatorFactory)) &&
       ok;
  ok = reg(env, "android/graphics/drawable/AnimatedVectorDrawable",
           kAnimatedVectorDrawable, n(kAnimatedVectorDrawable)) &&
       ok;
  ok = reg(env, "android/graphics/Matrix", kMatrix, n(kMatrix)) && ok;
  // The field first: the natives are no use without it.
  if (jclass cam = env->FindClass("android/graphics/Camera")) {
    g_camera_instance = env->GetFieldID(cam, "native_instance", "J");
    if (g_camera_instance == nullptr)
      env->ExceptionClear();
    env->DeleteLocalRef(cam);
  } else {
    env->ExceptionClear();
  }
  ok = reg(env, "android/graphics/Camera", kCamera, n(kCamera)) && ok;
  ok = reg(env, "android/graphics/RenderNode", kRenderNode, n(kRenderNode)) &&
       ok;
  ok = reg(env, "android/graphics/Paint", kPaint, n(kPaint)) && ok;
  ok = reg(env, "android/graphics/Shader", kShader, n(kShader)) && ok;
  ok = reg(env, "android/graphics/LinearGradient", kLinearGradient,
           n(kLinearGradient)) &&
       ok;
  ok = reg(env, "android/graphics/RadialGradient", kRadialGradient,
           n(kRadialGradient)) &&
       ok;
  ok = reg(env, "android/graphics/SweepGradient", kSweepGradient,
           n(kSweepGradient)) &&
       ok;
  ok = reg(env, "android/graphics/ComposeShader", kComposeShader,
           n(kComposeShader)) &&
       ok;
  ok = reg(env, "android/graphics/BitmapShader", kBitmapShader,
           n(kBitmapShader)) &&
       ok;
  ok = reg(env, "android/graphics/MaskFilter", kMaskFilter, n(kMaskFilter)) &&
       ok;
  ok = reg(env, "android/graphics/BlurMaskFilter", kBlurMaskFilter,
           n(kBlurMaskFilter)) &&
       ok;
  ok = reg(env, "android/graphics/EmbossMaskFilter", kEmbossMaskFilter,
           n(kEmbossMaskFilter)) &&
       ok;
  ok = reg(env, "android/graphics/ColorSpace$Rgb", kColorSpaceRgb,
           n(kColorSpaceRgb)) &&
       ok;
  ok = reg(env, "android/graphics/Region", kRegion, n(kRegion)) && ok;
  ok = reg(env, "android/graphics/Typeface", kTypeface, n(kTypeface)) && ok;
  ok = reg(env, "android/graphics/fonts/Font$Builder", kFontBuilder,
           n(kFontBuilder)) &&
       ok;
  ok = reg(env, "android/graphics/fonts/FontFamily$Builder", kFontFamilyBuilder,
           n(kFontFamilyBuilder)) &&
       ok;
  ok = reg(env, "android/graphics/fonts/FontFamily", kFontFamily,
           n(kFontFamily)) &&
       ok;
  ok = reg(env, "android/graphics/fonts/Font", kFont, n(kFont)) && ok;
  ok = reg(env, "android/graphics/Interpolator", kInterpolator,
           n(kInterpolator)) &&
       ok;
  ok = reg(env, "android/graphics/HardwareRenderer", kHardwareRenderer,
           n(kHardwareRenderer)) &&
       ok;
  // SurfaceTexture / TextureView hardware-layer path. Best-effort (a missing
  // native here must not gate the whole graphics floor): register the natives
  // and cache mSurfaceTexture. Absent -> a TextureView in the tree throws
  // UnsatisfiedLinkError and takes the View.draw traversal down.
  if (jclass st = env->FindClass("android/graphics/SurfaceTexture")) {
    g_st_field = env->GetFieldID(st, "mSurfaceTexture", "J");
    if (env->ExceptionCheck())
      env->ExceptionClear();
    reg(env, "android/graphics/SurfaceTexture", kSurfaceTexture,
        n(kSurfaceTexture));
    env->DeleteLocalRef(st);
  } else {
    env->ExceptionClear();
  }
  reg(env, "android/graphics/TextureLayer", kTextureLayer, n(kTextureLayer));
  if (jclass tv = env->FindClass("android/view/TextureView")) {
    g_tv_window_field = env->GetFieldID(tv, "mNativeWindow", "J");
    if (env->ExceptionCheck())
      env->ExceptionClear();
    reg(env, "android/view/TextureView", kTextureView, n(kTextureView));
    env->DeleteLocalRef(tv);
  } else {
    env->ExceptionClear();
  }
  ok = reg(env, "android/view/DisplayEventReceiver", kDisplayEventReceiver,
           n(kDisplayEventReceiver)) &&
       ok;
  ok = reg(env, "com/android/internal/util/VirtualRefBasePtr",
           kVirtualRefBasePtr, n(kVirtualRefBasePtr)) &&
       ok;
  ok = reg(env, "android/util/PathParser", kPathParser, n(kPathParser)) && ok;
  ok = reg(env, "android/graphics/drawable/VectorDrawable", kVectorDrawable,
           n(kVectorDrawable)) &&
       ok;
  // SurfaceControl no-op floor is best-effort — it must not gate the graphics
  // floor (a failure here would skip the font seam + demos in
  // load_acl_graphics). Absent -> dialogs still crash; present ->
  // ViewRootImpl.setView survives. Grown empirically against a real Dialog.
  reg(env, "android/view/SurfaceControl", kSurfaceControl, n(kSurfaceControl));
  reg(env, "android/view/SurfaceSession", kSurfaceSession, n(kSurfaceSession));
  return ok ? JNI_OK : JNI_ERR;
}
