// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
//
// Picks the build of the FFmpeg parts (ff_parts.h) that fits the FFmpeg of
// this system. ACL_FF_EACH, from the build, lists the majors of libavcodec
// a4l was built for.

#ifndef ACL_MEDIA_FF_DISPATCH_H
#define ACL_MEDIA_FF_DISPATCH_H

#include "ff_majors.h"

#if ACL_FF_HAVE_58
#define ACL_FF_NS ff58
#include "media/ff_parts.h"
#undef ACL_FF_NS
#endif
#if ACL_FF_HAVE_59
#define ACL_FF_NS ff59
#include "media/ff_parts.h"
#undef ACL_FF_NS
#endif
#if ACL_FF_HAVE_60
#define ACL_FF_NS ff60
#include "media/ff_parts.h"
#undef ACL_FF_NS
#endif
#if ACL_FF_HAVE_61
#define ACL_FF_NS ff61
#include "media/ff_parts.h"
#undef ACL_FF_NS
#endif
#if ACL_FF_HAVE_62
#define ACL_FF_NS ff62
#include "media/ff_parts.h"
#undef ACL_FF_NS
#endif
#if ACL_FF_HAVE_63
#define ACL_FF_NS ff63
#include "media/ff_parts.h"
#undef ACL_FF_NS
#endif

namespace acl::media {

// The major of libavcodec that is used: the newest that is installed and a4l
// was built for, or the one ACL_FFMPEG names. 0 where there is none. Looked
// for once.
int ff_major();
// What ff_major() looks for, done anew: `only` is a major, or 0 for any.
int find_ffmpeg(int only);

inline constexpr const char* kNoFfmpeg = "no FFmpeg this a4l was built for";

}  // namespace acl::media

#define ACL_FF_CASE(n, ...) \
  case n:                   \
    return ff##n::__VA_ARGS__;
// Returns what the call gives in the build that fits; goes on without one.
#define ACL_FF_RETURN(...)                \
  switch (::acl::media::ff_major()) {     \
    ACL_FF_EACH(ACL_FF_CASE, __VA_ARGS__) \
    default:                              \
      break;                              \
  }
// The same, with the newest build where none fits.
#define ACL_FF_RETURN_ANY(...)            \
  switch (::acl::media::ff_major()) {     \
    ACL_FF_EACH(ACL_FF_CASE, __VA_ARGS__) \
    default:                              \
      return ACL_FF_NEWEST::__VA_ARGS__;  \
  }

#endif  // ACL_MEDIA_FF_DISPATCH_H
