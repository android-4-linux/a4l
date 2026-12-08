# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l build of sdbus-c++ 2.2.1's library, after the sources, compile
# definitions and SONAME its own CMakeLists.txt gives (Kistler-Group/sdbus-cpp, LGPL-2.1-only).
# Only the library: no tests, code generator or examples.
#
# sdbus-c++ leaves out the libsystemd calls newer than LIBSYSTEMD_VERSION (#if in its
# sources), which its CMake takes from the libsystemd it builds against. libsystemd_api sets
# it lower, so a library built against a newer libsystemd still loads on a board with an
# older one.
project('sdbus-c++', 'cpp', 'c',
  version : '2.2.1',
  license : 'LGPL-2.1-only',
  meson_version : '>= 1.1.0',
  default_options : ['cpp_std=c++20', 'warning_level=0'])

libsystemd = dependency('libsystemd', version : '>= 238')
api = libsystemd.version().split('.')[0].to_int()
cap = get_option('libsystemd_api')
if cap > 0 and cap < api
  api = cap
endif
if api < 238
  error('sdbus-c++ needs libsystemd 238 or newer, not @0@'.format(api))
endif
message('sdbus-c++ built for libsystemd @0@ (against @1@)'.format(api, libsystemd.version()))

threads = dependency('threads')
cc_link_args = meson.get_compiler('cpp').get_supported_link_arguments('-Wl,--exclude-libs,ALL')
inc = include_directories('include')

lib = shared_library('sdbus-c++',
  'src/Connection.cpp',
  'src/Error.cpp',
  'src/Message.cpp',
  'src/Object.cpp',
  'src/Proxy.cpp',
  'src/Types.cpp',
  'src/Flags.cpp',
  'src/VTableUtils.c',
  'src/SdBus.cpp',
  include_directories : [inc, include_directories('src')],
  c_args : ['-DBUILD_LIB=1', '-DLIBSYSTEMD_VERSION=@0@'.format(api), '-DSDBUS_systemd',
            '-DSDBUS_HEADER=<systemd/sd-bus.h>'],
  cpp_args : ['-DBUILD_LIB=1', '-DLIBSYSTEMD_VERSION=@0@'.format(api), '-DSDBUS_systemd',
              '-DSDBUS_HEADER=<systemd/sd-bus.h>'],
  dependencies : [libsystemd, threads],
  gnu_symbol_visibility : 'default',
  # A build that links its C++ runtime statically (the arm64 board build: libc++.a) puts a
  # copy in this library too; it stays the library's own instead of being exported.
  link_args : cc_link_args,
  version : meson.project_version(),
  soversion : '2',
  install : true)

sdbus_cpp_dep = declare_dependency(
  link_with : lib,
  include_directories : inc,
  dependencies : threads,
  version : meson.project_version(),
  variables : {'libsystemd_api' : api.to_string()})
meson.override_dependency('sdbus-c++', sdbus_cpp_dep)
