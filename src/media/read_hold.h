// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; the kernel's dma-buf documentation
// (driver-api/dma-buf, "Implicit Fence Poll Support"). No GPL-3.0 sources.
//
// Give a decoder its buffer back only when nobody reads it any more.
//
// A frame on the screen is read by the GPU, and a compositor gives its
// wl_buffer back when it has asked the GPU for its last read, not when that
// read is done: with implicit synchronization the next writer waits. A GPU
// that draws into the buffer does wait, in the kernel. A V4L2 decoder does
// not: it decodes the next picture into the buffer under the read, and parts
// of a later picture show in an earlier one. So the wait is done here, before
// the decoder has the buffer.
#ifndef ACL_MEDIA_READ_HOLD_H
#define ACL_MEDIA_READ_HOLD_H

#include <memory>

#include "gfx/dmabuf_frame.h"

namespace acl::media {

// `keep`, for `frame`'s DmabufFrame::hold. When the last copy of what is
// returned goes, `keep` is dropped at once if every read of the frame's
// buffers is done, and when it is otherwise, on a thread of its own: the
// caller never waits. A read that does not end is waited for kReadWaitMs.
//
// The frame's descriptors must stay open for as long as `keep` is held.
constexpr int kReadWaitMs = 200;
std::shared_ptr<void> hold_until_read(const gfx::DmabufFrame& frame,
                                      std::shared_ptr<void> keep);

}  // namespace acl::media

#endif  // ACL_MEDIA_READ_HOLD_H
