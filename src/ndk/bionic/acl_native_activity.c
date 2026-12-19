// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. The API is the NDK's android/input.h and
// android/native_activity.h (Apache-2.0), implemented here from their
// documentation. No GPL-3.0 sources.
//
// The NativeActivity half of a4l's libandroid.so: the input queue an app's
// native code reads (AInputQueue), the events in it (AInputEvent, AKeyEvent,
// AMotionEvent), and the ANativeActivity_* calls back into the activity.
//
// A queue is a ring of acl_input_event (acl_input_queue.h) with an eventfd.
// a4l's host side pushes into it from the main thread with
// acl_input_queue_push; the app reads it on the thread whose ALooper it
// attached the queue to (android_native_app_glue's). One writer and one
// reader, so the ring needs no lock: the writer owns `head`, the reader owns
// `tail`. AInputQueue_getEvent hands out a copy the app gives back with
// AInputQueue_finishEvent.
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <android/input.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <jni.h>

#include "acl_input_queue.h"

#define ACL_EXPORT __attribute__((visibility("default")))

// ── The queue ────────────────────────────────────────────────────────────────

#define ACL_INPUT_RING 256  // a power of two

struct AInputQueue {
  int fd;  // eventfd: readable while events wait
  ALooper* looper;
  uint32_t head;  // next slot the writer fills (__atomic_* only)
  uint32_t tail;  // next slot the reader takes (__atomic_* only)
  acl_input_event ring[ACL_INPUT_RING];
};

// What AInputQueue_getEvent hands out. The NDK's AInputEvent is opaque.
struct AInputEvent {
  acl_input_event e;
};

ACL_EXPORT AInputQueue* acl_input_queue_create(void) {
  AInputQueue* q = (AInputQueue*)calloc(1, sizeof(AInputQueue));
  if (q == NULL)
    return NULL;
  q->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (q->fd < 0) {
    free(q);
    return NULL;
  }
  return q;
}

ACL_EXPORT void acl_input_queue_destroy(AInputQueue* q) {
  if (q == NULL)
    return;
  if (q->looper != NULL)
    ALooper_removeFd(q->looper, q->fd);
  close(q->fd);
  free(q);
}

// The writer. 0 queued, -1 dropped (the app has fallen a ring behind).
ACL_EXPORT int acl_input_queue_push(AInputQueue* q, const acl_input_event* e) {
  if (q == NULL || e == NULL)
    return -1;
  const uint32_t head = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
  const uint32_t tail = __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE);
  if (head - tail >= ACL_INPUT_RING)
    return -1;
  q->ring[head & (ACL_INPUT_RING - 1)] = *e;
  __atomic_store_n(&q->head, head + 1, __ATOMIC_RELEASE);
  const uint64_t one = 1;
  while (write(q->fd, &one, sizeof(one)) < 0 && errno == EINTR) {
  }
  return 0;
}

ACL_EXPORT void AInputQueue_attachLooper(AInputQueue* q,
                                         ALooper* looper,
                                         int ident,
                                         ALooper_callbackFunc callback,
                                         void* data) {
  if (q == NULL || looper == NULL)
    return;
  if (q->looper != NULL)
    ALooper_removeFd(q->looper, q->fd);
  q->looper = looper;
  ALooper_addFd(looper, q->fd, ident, ALOOPER_EVENT_INPUT, callback, data);
}

ACL_EXPORT void AInputQueue_detachLooper(AInputQueue* q) {
  if (q == NULL || q->looper == NULL)
    return;
  ALooper_removeFd(q->looper, q->fd);
  q->looper = NULL;
}

ACL_EXPORT int32_t AInputQueue_hasEvents(AInputQueue* q) {
  if (q == NULL)
    return -EINVAL;
  return __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) !=
                 __atomic_load_n(&q->tail, __ATOMIC_RELAXED)
             ? 1
             : 0;
}

ACL_EXPORT int32_t AInputQueue_getEvent(AInputQueue* q, AInputEvent** out) {
  if (q == NULL || out == NULL)
    return -EINVAL;
  *out = NULL;
  uint32_t tail = __atomic_load_n(&q->tail, __ATOMIC_RELAXED);
  if (__atomic_load_n(&q->head, __ATOMIC_ACQUIRE) == tail) {
    // Empty: clear the eventfd, then look again. An event pushed after the
    // clear writes the eventfd again, so the looper is woken for it.
    uint64_t n;
    while (read(q->fd, &n, sizeof(n)) < 0 && errno == EINTR) {
    }
    if (__atomic_load_n(&q->head, __ATOMIC_ACQUIRE) == tail)
      return -EAGAIN;
  }
  AInputEvent* ev = (AInputEvent*)malloc(sizeof(AInputEvent));
  if (ev == NULL)
    return -ENOMEM;
  ev->e = q->ring[tail & (ACL_INPUT_RING - 1)];
  __atomic_store_n(&q->tail, tail + 1, __ATOMIC_RELEASE);
  *out = ev;
  return 0;
}

// No input method sits in front of the app, so nothing is predispatched.
ACL_EXPORT int32_t AInputQueue_preDispatchEvent(AInputQueue* q,
                                                AInputEvent* e) {
  (void)q;
  (void)e;
  return 0;
}

ACL_EXPORT void AInputQueue_finishEvent(AInputQueue* q,
                                        AInputEvent* e,
                                        int handled) {
  (void)q;
  (void)handled;
  free(e);
}

// ── Events ───────────────────────────────────────────────────────────────────

static const acl_input_pointer* pointer_at(const AInputEvent* e, size_t i) {
  static const acl_input_pointer kNone;
  if (e == NULL || i >= (size_t)e->e.pointer_count ||
      i >= ACL_INPUT_MAX_POINTERS)
    return &kNone;
  return &e->e.pointers[i];
}

ACL_EXPORT int32_t AInputEvent_getType(const AInputEvent* e) {
  return e != NULL ? e->e.type : 0;
}
ACL_EXPORT int32_t AInputEvent_getDeviceId(const AInputEvent* e) {
  return e != NULL ? e->e.device_id : 0;
}
ACL_EXPORT int32_t AInputEvent_getSource(const AInputEvent* e) {
  return e != NULL ? e->e.source : 0;
}

ACL_EXPORT int32_t AKeyEvent_getAction(const AInputEvent* e) {
  return e != NULL ? e->e.action : 0;
}
ACL_EXPORT int32_t AKeyEvent_getFlags(const AInputEvent* e) {
  return e != NULL ? e->e.flags : 0;
}
ACL_EXPORT int32_t AKeyEvent_getKeyCode(const AInputEvent* e) {
  return e != NULL ? e->e.key_code : 0;
}
ACL_EXPORT int32_t AKeyEvent_getScanCode(const AInputEvent* e) {
  return e != NULL ? e->e.scan_code : 0;
}
ACL_EXPORT int32_t AKeyEvent_getMetaState(const AInputEvent* e) {
  return e != NULL ? e->e.meta_state : 0;
}
ACL_EXPORT int32_t AKeyEvent_getRepeatCount(const AInputEvent* e) {
  return e != NULL ? e->e.repeat_count : 0;
}
ACL_EXPORT int64_t AKeyEvent_getDownTime(const AInputEvent* e) {
  return e != NULL ? e->e.down_time : 0;
}
ACL_EXPORT int64_t AKeyEvent_getEventTime(const AInputEvent* e) {
  return e != NULL ? e->e.event_time : 0;
}

ACL_EXPORT int32_t AMotionEvent_getAction(const AInputEvent* e) {
  return e != NULL ? e->e.action : 0;
}
ACL_EXPORT int32_t AMotionEvent_getFlags(const AInputEvent* e) {
  return e != NULL ? e->e.flags : 0;
}
ACL_EXPORT int32_t AMotionEvent_getMetaState(const AInputEvent* e) {
  return e != NULL ? e->e.meta_state : 0;
}
ACL_EXPORT int32_t AMotionEvent_getButtonState(const AInputEvent* e) {
  return e != NULL ? e->e.button_state : 0;
}
ACL_EXPORT int32_t AMotionEvent_getEdgeFlags(const AInputEvent* e) {
  return e != NULL ? e->e.edge_flags : 0;
}
ACL_EXPORT int64_t AMotionEvent_getDownTime(const AInputEvent* e) {
  return e != NULL ? e->e.down_time : 0;
}
ACL_EXPORT int64_t AMotionEvent_getEventTime(const AInputEvent* e) {
  return e != NULL ? e->e.event_time : 0;
}
ACL_EXPORT float AMotionEvent_getXOffset(const AInputEvent* e) {
  return e != NULL ? e->e.x_offset : 0.0f;
}
ACL_EXPORT float AMotionEvent_getYOffset(const AInputEvent* e) {
  return e != NULL ? e->e.y_offset : 0.0f;
}
ACL_EXPORT float AMotionEvent_getXPrecision(const AInputEvent* e) {
  return e != NULL ? e->e.x_precision : 1.0f;
}
ACL_EXPORT float AMotionEvent_getYPrecision(const AInputEvent* e) {
  return e != NULL ? e->e.y_precision : 1.0f;
}
ACL_EXPORT size_t AMotionEvent_getPointerCount(const AInputEvent* e) {
  return e != NULL ? (size_t)e->e.pointer_count : 0;
}
ACL_EXPORT int32_t AMotionEvent_getPointerId(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->id;
}
ACL_EXPORT int32_t AMotionEvent_getToolType(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->tool_type;
}
ACL_EXPORT float AMotionEvent_getRawX(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->x + (e != NULL ? e->e.x_offset : 0.0f);
}
ACL_EXPORT float AMotionEvent_getRawY(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->y + (e != NULL ? e->e.y_offset : 0.0f);
}
ACL_EXPORT float AMotionEvent_getX(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->x;
}
ACL_EXPORT float AMotionEvent_getY(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->y;
}
ACL_EXPORT float AMotionEvent_getPressure(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->pressure;
}
ACL_EXPORT float AMotionEvent_getSize(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->size;
}
ACL_EXPORT float AMotionEvent_getTouchMajor(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->touch_major;
}
ACL_EXPORT float AMotionEvent_getTouchMinor(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->touch_minor;
}
ACL_EXPORT float AMotionEvent_getToolMajor(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->tool_major;
}
ACL_EXPORT float AMotionEvent_getToolMinor(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->tool_minor;
}
ACL_EXPORT float AMotionEvent_getOrientation(const AInputEvent* e, size_t i) {
  return pointer_at(e, i)->orientation;
}
ACL_EXPORT float AMotionEvent_getAxisValue(const AInputEvent* e,
                                           int32_t axis,
                                           size_t i) {
  const acl_input_pointer* p = pointer_at(e, i);
  switch (axis) {
    case AMOTION_EVENT_AXIS_X:
      return p->x;
    case AMOTION_EVENT_AXIS_Y:
      return p->y;
    case AMOTION_EVENT_AXIS_PRESSURE:
      return p->pressure;
    case AMOTION_EVENT_AXIS_SIZE:
      return p->size;
    case AMOTION_EVENT_AXIS_TOUCH_MAJOR:
      return p->touch_major;
    case AMOTION_EVENT_AXIS_TOUCH_MINOR:
      return p->touch_minor;
    case AMOTION_EVENT_AXIS_TOOL_MAJOR:
      return p->tool_major;
    case AMOTION_EVENT_AXIS_TOOL_MINOR:
      return p->tool_minor;
    case AMOTION_EVENT_AXIS_ORIENTATION:
      return p->orientation;
    default:
      return 0.0f;
  }
}
// Each event carries its newest sample only; moves are not batched.
ACL_EXPORT size_t AMotionEvent_getHistorySize(const AInputEvent* e) {
  (void)e;
  return 0;
}
ACL_EXPORT int64_t AMotionEvent_getHistoricalEventTime(const AInputEvent* e,
                                                       size_t h) {
  (void)h;
  return AMotionEvent_getEventTime(e);
}
ACL_EXPORT float AMotionEvent_getHistoricalX(const AInputEvent* e,
                                             size_t i,
                                             size_t h) {
  (void)h;
  return AMotionEvent_getX(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalY(const AInputEvent* e,
                                             size_t i,
                                             size_t h) {
  (void)h;
  return AMotionEvent_getY(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalRawX(const AInputEvent* e,
                                                size_t i,
                                                size_t h) {
  (void)h;
  return AMotionEvent_getRawX(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalRawY(const AInputEvent* e,
                                                size_t i,
                                                size_t h) {
  (void)h;
  return AMotionEvent_getRawY(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalPressure(const AInputEvent* e,
                                                    size_t i,
                                                    size_t h) {
  (void)h;
  return AMotionEvent_getPressure(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalSize(const AInputEvent* e,
                                                size_t i,
                                                size_t h) {
  (void)h;
  return AMotionEvent_getSize(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalTouchMajor(const AInputEvent* e,
                                                      size_t i,
                                                      size_t h) {
  (void)h;
  return AMotionEvent_getTouchMajor(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalTouchMinor(const AInputEvent* e,
                                                      size_t i,
                                                      size_t h) {
  (void)h;
  return AMotionEvent_getTouchMinor(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalToolMajor(const AInputEvent* e,
                                                     size_t i,
                                                     size_t h) {
  (void)h;
  return AMotionEvent_getToolMajor(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalToolMinor(const AInputEvent* e,
                                                     size_t i,
                                                     size_t h) {
  (void)h;
  return AMotionEvent_getToolMinor(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalOrientation(const AInputEvent* e,
                                                       size_t i,
                                                       size_t h) {
  (void)h;
  return AMotionEvent_getOrientation(e, i);
}
ACL_EXPORT float AMotionEvent_getHistoricalAxisValue(const AInputEvent* e,
                                                     int32_t axis,
                                                     size_t i,
                                                     size_t h) {
  (void)h;
  return AMotionEvent_getAxisValue(e, axis, i);
}

// ── ANativeActivity_* ────────────────────────────────────────────────────────
// Each asks a4l's org.acl.internal.NativeActivityHost to act on the activity
// on the main thread, as Android's own posts the request to it. The app may
// call these from any thread, so the JNIEnv is this thread's, attaching it if
// it has none.

static JNIEnv* thread_env(ANativeActivity* a) {
  if (a == NULL || a->vm == NULL)
    return NULL;
  JNIEnv* env = NULL;
  if ((*a->vm)->GetEnv(a->vm, (void**)&env, JNI_VERSION_1_6) == JNI_OK)
    return env;
  if ((*a->vm)->AttachCurrentThread(a->vm, &env, NULL) != JNI_OK)
    return NULL;
  return env;
}

static void to_host(ANativeActivity* a,
                    const char* method,
                    int32_t arg0,
                    int32_t arg1) {
  JNIEnv* env = thread_env(a);
  if (env == NULL)
    return;
  jclass c = (*env)->FindClass(env, "org/acl/internal/NativeActivityHost");
  if (c == NULL) {
    (*env)->ExceptionClear(env);
    return;
  }
  jmethodID m =
      (*env)->GetStaticMethodID(env, c, method, "(Landroid/app/Activity;II)V");
  if (m != NULL)
    (*env)->CallStaticVoidMethod(env, c, m, a->clazz, (jint)arg0, (jint)arg1);
  if ((*env)->ExceptionCheck(env))
    (*env)->ExceptionClear(env);
  (*env)->DeleteLocalRef(env, c);
}

ACL_EXPORT void ANativeActivity_finish(ANativeActivity* a) {
  to_host(a, "finish", 0, 0);
}
ACL_EXPORT void ANativeActivity_setWindowFormat(ANativeActivity* a,
                                                int32_t format) {
  to_host(a, "setWindowFormat", format, 0);
}
ACL_EXPORT void ANativeActivity_setWindowFlags(ANativeActivity* a,
                                               uint32_t add,
                                               uint32_t remove) {
  to_host(a, "setWindowFlags", (int32_t)add, (int32_t)remove);
}
ACL_EXPORT void ANativeActivity_showSoftInput(ANativeActivity* a,
                                              uint32_t flags) {
  to_host(a, "showSoftInput", (int32_t)flags, 0);
}
ACL_EXPORT void ANativeActivity_hideSoftInput(ANativeActivity* a,
                                              uint32_t flags) {
  to_host(a, "hideSoftInput", (int32_t)flags, 0);
}
