# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l; libcamera's public C++ API (CameraManager, Camera::properties).
# No GPL-3.0 sources.
#
# svc/camera — the host's cameras, from libcamera, behind android.hardware.Camera. Without
# libcamera it builds and lists none.
camera_deps = [fmt_dep, jni_dep, dependency('threads')]
if have_libcamera
  camera_deps += libcamera_dep
endif
camera_lib = static_library(
  'acl_svc_camera',
  files('camera.cpp', 'camera_jni.cpp', 'focus.cpp', 'picture.cpp', 'preview.cpp'),
  include_directories : [config_inc, core_inc],
  dependencies : camera_deps,
  link_with : gfx_lib,   # the buffers a frame is copied into
)
module_libs += camera_lib

# Dev tool: list the cameras a4l sees, as an app would be told of them (no JVM).
acl_camera_probe = executable(
  'acl-camera-probe',
  files('camera_probe_main.cpp'),
  include_directories : [config_inc, core_inc],
  link_with : [camera_lib, acl_log],
  dependencies : camera_deps,
  install : false,
  build_rpath : a4l_lib_rpath,
)
