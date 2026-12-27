/* SPDX-License-Identifier: Apache-2.0 */
/* Provenance: original a4l; compiles AOSP's system/media/camera (Apache-2.0) in
 * place. No GPL-3.0 sources.
 *
 * AOSP has libcamera_metadata as a shared library only, which each runtime a4l
 * is staged with would have to carry. Its one source, with the table of tags it
 * includes, is compiled in here. */
#include "camera_metadata.c"
