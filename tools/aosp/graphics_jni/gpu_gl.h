// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l implementation. No GPL-3.0 sources.
//
// The present path for a GPU without a usable Vulkan driver: Ganesh on OpenGL
// ES, and dma-bufs from GBM. gpu_dmabuf.cpp draws the frame into a surface of
// context() as it does with Vulkan, and this file copies it into the buffer the
// compositor is given; a recorded frame is drawn into that buffer. All of it
// runs on the thread that renders frames.
#ifndef ACL_GRAPHICS_JNI_GPU_GL_H_
#define ACL_GRAPHICS_JNI_GPU_GL_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "GrContextOptions.h"
#include "GrDirectContext.h"
#include "SkImage.h"
#include "SkSurface.h"

// One dma-buf frame, as a4l's present code declares it.
extern "C" struct AclDmabuf {
  int fd;
  uint32_t width, height;
  uint32_t plane_count;
  uint32_t offsets[4];
  uint32_t strides[4];
  uint64_t modifier;
  uint32_t drm_format;
};

namespace acl_gl {

// Brings up OpenGL ES on a render node: ACL_DRM_RENDER_NODE, or the first one
// that has it. False, with a line on stderr, where there is none.
bool open_device();
// Names the GPU and its driver release, for the shader cache's directory.
std::string driver_id();
// Makes Skia's context. After open_device().
sk_sp<GrDirectContext> make_context(const GrContextOptions& options);
// Makes the context current on this thread, if it is not.
bool make_current();

// The frame buffer of slot `index`, allocated on first use in a layout the
// compositor takes (`allowed`; empty when it did not say).
bool target(int index,
            int w,
            int h,
            const std::vector<uint64_t>& allowed,
            GrDirectContext* gr,
            AclDmabuf* out);
// The surface of slot `index`, to draw a frame into the buffer itself. Null
// before target().
SkSurface* slot_surface(int index);
// Copies the rendered frame into slot `index` and waits for the GPU.
bool copy_into(int index, SkSurface* frame, GrDirectContext* gr);
// Lets go of every slot: the window changed size.
void drop_targets(GrDirectContext* gr);

// One RGBX frame of a SurfaceTexture as a texture image over its own memory,
// without a copy. The import of a buffer is kept for the frames it brings
// next. Null when the driver does not take the buffer; `keep` goes when Skia
// has finished with the image. Present thread, the context current.
sk_sp<SkImage> import_frame(GrDirectContext* gr,
                            int fd,
                            uint32_t width,
                            uint32_t height,
                            uint32_t stride,
                            uint32_t offset,
                            uint32_t drm_format,
                            uint64_t modifier,
                            std::shared_ptr<void> keep,
                            bool alpha = false);

}  // namespace acl_gl

#endif  // ACL_GRAPHICS_JNI_GPU_GL_H_
