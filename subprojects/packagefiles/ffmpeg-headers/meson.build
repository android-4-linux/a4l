# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l build file. No GPL-3.0 sources.
#
# FFmpeg's public headers and nothing else. libavutil/avconfig.h is written by FFmpeg's configure;
# both of its settings only choose between implementations of inline helpers.
project('ffmpeg-headers', 'c', license : 'LGPL-2.1-or-later')
subdir('a4l-generated/libavutil')
headers_dep = declare_dependency(
  include_directories : include_directories('a4l-generated', '.', is_system : true),
)
