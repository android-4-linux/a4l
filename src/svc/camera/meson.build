# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l; libcamera's public C++ API (CameraManager, Camera::properties).
# No GPL-3.0 sources.
#
# svc/camera — the host's cameras, from libcamera, behind android.hardware.Camera. Without
# the module below it lists none.
camera_deps = [fmt_dep, jni_dep, dependency('threads'), dependency('dl')]
camera_lib = static_library(
  'acl_svc_camera',
  files('camera.cpp', 'camera_jni.cpp', 'focus.cpp', 'picture.cpp', 'preview.cpp', 'source.cpp'),
  include_directories : [config_inc, core_inc],
  dependencies : camera_deps,
  link_with : gfx_lib,   # the buffers a frame is copied into
)
module_libs += camera_lib

# All of a4l that is linked with libcamera, loaded when an app first asks for a camera. It has
# to be built for the libcamera of the system it runs on: that library's interface and soname
# change with each release. A copy for several systems may have one for each beside it, under
# names of their own (libacl-camera-0.7.so): the first that loads is used.
acl_camera_module = []
if have_libcamera
  acl_camera_module += shared_module(
    'acl-camera',
    files('module.cpp'),
    include_directories : [core_inc],
    dependencies : [libcamera_dep],
    gnu_symbol_visibility : 'hidden',
    install : true,
    install_dir : get_option('prefix') / get_option('libdir') / 'a4l',
  )
endif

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
