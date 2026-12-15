// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the library's name and what it exports follow the
// NDK's <android/native_window.h> and <android/hardware_buffer.h> (AOSP,
// Apache-2.0). No GPL-3.0 sources.
//
// Staged as bionic libnativewindow.so. The NDK has ANativeWindow_* in both
// libandroid.so and libnativewindow.so, and AHardwareBuffer_* in the second; an
// app's library links either. a4l's are all in its libandroid.so, which this
// library depends on: the linker finds them there for a library that links this
// one, and dlsym() finds them there for a handle to it.
