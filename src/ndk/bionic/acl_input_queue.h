// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. Field meanings follow the NDK's android/input.h
// (Apache-2.0). No GPL-3.0 sources.
//
// An input event as a4l hands it to an app's AInputQueue (NativeActivity).
// The host side (runtime/native_activity_jni.cpp) fills one from a Java
// KeyEvent or MotionEvent; a4l's libandroid.so (acl_native_activity.c) queues
// it and answers the NDK's AInputEvent, AKeyEvent and AMotionEvent calls from
// it. Plain data, no pointers: it is copied across the bionic boundary.
//
// Plain C: compiled for bionic (C) and for the host (C++).
#ifndef ACL_NDK_BIONIC_ACL_INPUT_QUEUE_H_
#define ACL_NDK_BIONIC_ACL_INPUT_QUEUE_H_

#include <stdint.h>

#define ACL_INPUT_MAX_POINTERS 16

typedef struct acl_input_pointer {
  int32_t id;
  int32_t tool_type;
  float x;
  float y;
  float pressure;
  float size;
  float touch_major;
  float touch_minor;
  float tool_major;
  float tool_minor;
  float orientation;
} acl_input_pointer;

typedef struct acl_input_event {
  int32_t type;  // AINPUT_EVENT_TYPE_KEY (1) or AINPUT_EVENT_TYPE_MOTION (2)
  int32_t device_id;
  int32_t source;
  int32_t display_id;
  int32_t action;
  int32_t flags;
  int32_t meta_state;
  // Key events.
  int32_t key_code;
  int32_t scan_code;
  int32_t repeat_count;
  // Motion events.
  int32_t button_state;
  int32_t edge_flags;
  int32_t pointer_count;
  float x_offset;  // raw - x: where the window is on the screen
  float y_offset;
  float x_precision;
  float y_precision;
  int64_t down_time;   // nanoseconds, CLOCK_MONOTONIC
  int64_t event_time;  // nanoseconds, CLOCK_MONOTONIC
  acl_input_pointer pointers[ACL_INPUT_MAX_POINTERS];
} acl_input_event;

#endif  // ACL_NDK_BIONIC_ACL_INPUT_QUEUE_H_
