// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the EGL 1.4 specification's attribute lists
// (EGL_SURFACE_TYPE and its bits); the Khronos registry's
// EGL_ANDROID_recordable and EGL_ANDROID_framebuffer_target. No GPL-3.0
// sources.
#ifndef ACL_GFX_EGL_ATTRIBS_H
#define ACL_GFX_EGL_ATTRIBS_H

#include <cstddef>
#include <vector>

namespace acl::gfx {

// EGL's values, so that this header needs no EGL headers. EGLint is an int.
inline constexpr int kEglNone = 0x3038;
inline constexpr int kEglSurfaceType = 0x3033;
inline constexpr int kEglPbufferBit = 0x0001;
inline constexpr int kEglWindowBit = 0x0004;

// A copy of the EGL_NONE-terminated config attribute list `attribs` in which
// an EGL_SURFACE_TYPE that asks for `from_bit` asks for `to_bit` instead. For
// a display that has configs for one kind of surface only: Mesa's gbm
// platform has window configs and no pbuffer ones, its surfaceless platform
// the reverse. Empty when the list is null, does not ask for `from_bit`, or
// is longer than a config attribute list can be.
inline std::vector<int> egl_surface_type_swapped(const int* attribs,
                                                 int from_bit,
                                                 int to_bit) {
  constexpr std::size_t kMaxPairs = 64;
  std::vector<int> out;
  if (attribs == nullptr)
    return out;
  bool asked = false;
  for (const int* p = attribs; *p != kEglNone; p += 2) {
    if (out.size() >= 2 * kMaxPairs)
      return {};  // not an attribute list
    int value = p[1];
    if (p[0] == kEglSurfaceType && (value & from_bit) != 0) {
      value = (value & ~from_bit) | to_bit;
      asked = true;
    }
    out.push_back(p[0]);
    out.push_back(value);
  }
  if (!asked)
    return {};
  out.push_back(kEglNone);
  return out;
}

inline constexpr int kEglRenderableType = 0x3040;
inline constexpr int kEglOpenGlEsBit = 0x0001;
inline constexpr int kEglOpenGlEs2Bit = 0x0004;

// A copy of the config attribute list `attribs` that asks for an OpenGL ES 2
// config where the list asks for an OpenGL ES 1 one, which is also what a list
// that names no EGL_RENDERABLE_TYPE asks for. Every Android config renders
// ES 1, so an app may choose its config before it says which version it
// wants (GLSurfaceView.setEGLConfigChooser before setEGLContextClientVersion);
// a Mesa built without ES 1 has no such config. A null list is the default
// list. Empty when the list names a type without the ES 1 bit, or is longer
// than a config attribute list can be.
inline std::vector<int> egl_renderable_es1_as_es2(const int* attribs) {
  constexpr std::size_t kMaxPairs = 64;
  std::vector<int> out;
  bool named = false;
  for (const int* p = attribs; p != nullptr && *p != kEglNone; p += 2) {
    if (out.size() >= 2 * kMaxPairs)
      return {};  // not an attribute list
    int value = p[1];
    if (p[0] == kEglRenderableType) {
      if ((value & kEglOpenGlEsBit) == 0)
        return {};
      value = (value & ~kEglOpenGlEsBit) | kEglOpenGlEs2Bit;
      named = true;
    }
    out.push_back(p[0]);
    out.push_back(value);
  }
  if (!named) {
    out.push_back(kEglRenderableType);
    out.push_back(kEglOpenGlEs2Bit);
  }
  out.push_back(kEglNone);
  return out;
}

inline constexpr int kEglContextClientVersion = 0x3098;

// A copy of the context attribute list `attribs` that asks for an OpenGL ES 2
// context where the list asks for an ES 1 one, which is also what a list that
// names no EGL_CONTEXT_CLIENT_VERSION asks for. The partner of
// egl_renderable_es1_as_es2: an app that chose its config with no type named
// was handed an ES 2 config on a Mesa with no ES 1, and goes on to ask that
// config for an ES 1 context (GLSurfaceView with no
// setEGLContextClientVersion; Zoom's GPU probe). A null list is the default
// list. Empty when the list asks for another version, or is longer than a
// context attribute list can be.
inline std::vector<int> egl_context_es1_as_es2(const int* attribs) {
  constexpr std::size_t kMaxPairs = 64;
  std::vector<int> out;
  bool named = false;
  for (const int* p = attribs; p != nullptr && *p != kEglNone; p += 2) {
    if (out.size() >= 2 * kMaxPairs)
      return {};  // not an attribute list
    int value = p[1];
    if (p[0] == kEglContextClientVersion) {
      if (value != 1)
        return {};
      value = 2;
      named = true;
    }
    out.push_back(p[0]);
    out.push_back(value);
  }
  if (!named) {
    out.push_back(kEglContextClientVersion);
    out.push_back(2);
  }
  out.push_back(kEglNone);
  return out;
}

inline constexpr int kEglSampleBuffers = 0x3032;
inline constexpr int kEglSamples = 0x3031;

// The EGL_SAMPLES a config attribute list asks for, or 0.
inline int egl_samples_asked(const int* attribs) {
  constexpr std::size_t kMaxPairs = 64;
  std::size_t pairs = 0;
  for (const int* p = attribs; p != nullptr && *p != kEglNone; p += 2) {
    if (++pairs > kMaxPairs)
      return 0;
    if (p[0] == kEglSamples)
      return p[1] > 0 ? p[1] : 0;
  }
  return 0;
}

// A copy of the config attribute list `attribs` that asks for `samples`
// samples a pixel where it asks for more, and for no multisample buffer at
// all when `samples` is below 2. For a GPU that multisamples less than an app
// asks: an engine that asks for 8 samples and is offered no config does not
// start, where with 4 it draws. Empty when the list does not ask for more
// than `samples`, or is longer than a config attribute list can be.
inline std::vector<int> egl_samples_lowered(const int* attribs, int samples) {
  constexpr std::size_t kMaxPairs = 64;
  if (samples < 2)
    samples = 0;
  if (egl_samples_asked(attribs) <= samples)
    return {};
  std::vector<int> out;
  for (const int* p = attribs; *p != kEglNone; p += 2) {
    if (out.size() >= 2 * kMaxPairs)
      return {};  // not an attribute list
    int value = p[1];
    if (p[0] == kEglSamples)
      value = samples;
    else if (p[0] == kEglSampleBuffers && samples == 0)
      value = 0;
    out.push_back(p[0]);
    out.push_back(value);
  }
  out.push_back(kEglNone);
  return out;
}

inline constexpr int kEglRecordableAndroid = 0x3142;
inline constexpr int kEglFramebufferTargetAndroid = 0x3147;

// Whether `attribute` is one of a config that only Android's EGL knows: that a
// video encoder can take its pictures, and that the display can show them.
inline bool egl_attrib_is_androids(int attribute) {
  return attribute == kEglRecordableAndroid ||
         attribute == kEglFramebufferTargetAndroid;
}

// A copy of the config attribute list `attribs` without the attributes only
// Android's EGL knows. Mesa refuses the whole list for one of them
// (EGL_BAD_ATTRIBUTE), so an app that asks for a recordable config has none.
// Every config is as good for either use here: a4l reads the pictures back or
// hands them on as dma-bufs. Empty when the list has none of them, or is
// longer than a config attribute list can be.
inline std::vector<int> egl_android_attribs_dropped(const int* attribs) {
  constexpr std::size_t kMaxPairs = 64;
  std::vector<int> out;
  bool dropped = false;
  std::size_t pairs = 0;
  for (const int* p = attribs; p != nullptr && *p != kEglNone; p += 2) {
    if (++pairs > kMaxPairs)
      return {};  // not an attribute list
    if (egl_attrib_is_androids(p[0])) {
      dropped = true;
      continue;
    }
    out.push_back(p[0]);
    out.push_back(p[1]);
  }
  if (!dropped)
    return {};
  out.push_back(kEglNone);
  return out;
}

}  // namespace acl::gfx

#endif  // ACL_GFX_EGL_ATTRIBS_H
