// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. The object layout is flat_binder_object from the
// kernel UAPI header <linux/android/binder.h>; the Parcel members called are
// AOSP libbinder's (Apache-2.0), reached by their exported names. No GPL-3.0
// sources.
//
// Binder objects in a Parcel, and the natives under org.acl.internal.BinderLink
// (#155: Binder between a4l processes, over a Unix socket in place of the
// kernel driver).
//
// A binder an app writes to a Parcel is kept in HostBootstrap's handle table
// and goes into the Parcel as a flat_binder_object whose cookie is the handle
// and whose binder field is 0. libbinder then lists it among the Parcel's
// objects, as it does a file descriptor, and keeps that list right through
// appendFrom, setDataSize and recycling; with the binder field 0 it takes no
// reference on anything (acquire_object and release_object look at that
// field first). A link sends a Parcel as its bytes plus that list, and the
// receiving end builds the same Parcel back with each object in its place.
//
// A Parcel never reaches a kernel Binder driver here, so the cookie is never
// read as a pointer.
#include "runtime/binder_link_jni.h"

#include <dlfcn.h>
#include <fcntl.h>
// Before the UAPI header: older copies of it use uid_t without including it.
#include <sys/types.h>
// clang-format off
#include <linux/android/binder.h>
// clang-format on
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "log/log.h"

namespace acl::runtime {
namespace {

constexpr const char* kTag = "acl.binder";

// What one message carries at most: objects in a Parcel, and descriptors.
constexpr std::size_t kMaxObjects = 1024;
constexpr std::size_t kMaxFds = 64;
// A message up to this size goes in the datagram; a larger one in a sealed
// memfd sent with it, up to kMaxLarge.
constexpr std::size_t kMaxInline = 60 * 1024;
constexpr std::size_t kMaxLarge = 64U * 1024 * 1024;
constexpr std::uint32_t kFrameInline = 1;
constexpr std::uint32_t kFrameMemfd = 2;
constexpr unsigned kSeals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE;

// Kinds in the object list Java sees: {offset, kind, value} per object.
constexpr jlong kKindBinder = 0;  // value: HostBootstrap handle
constexpr jlong kKindFd = 1;      // value: the descriptor
constexpr jlong kKindOther = 2;   // value: the object's type; not sent

// libbinder's Parcel, by its exported names.
using WriteObjectFn = std::int32_t (*)(void*, const flat_binder_object&, bool);
using ReadObjectFn = const flat_binder_object* (*)(const void*, bool);
using WriteFn = std::int32_t (*)(void*, const void*, std::size_t);
using WriteFdFn = std::int32_t (*)(void*, int, bool);
using SetPosFn = void (*)(const void*, std::size_t);
using SetSizeFn = std::int32_t (*)(void*, std::size_t);
using AddrFn = std::uintptr_t (*)(const void*);
using SizeFn = std::size_t (*)(const void*);

struct ParcelApi {
  WriteObjectFn write_object = nullptr;
  ReadObjectFn read_object = nullptr;
  WriteFn write = nullptr;
  WriteFdFn write_fd = nullptr;
  SetPosFn set_position = nullptr;
  SetSizeFn set_size = nullptr;
  AddrFn ipc_data = nullptr;
  SizeFn ipc_data_size = nullptr;
  AddrFn ipc_objects = nullptr;
  SizeFn ipc_objects_count = nullptr;

  bool complete() const {
    return write_object != nullptr && read_object != nullptr &&
           write != nullptr && write_fd != nullptr && set_position != nullptr &&
           set_size != nullptr && ipc_data != nullptr &&
           ipc_data_size != nullptr && ipc_objects != nullptr &&
           ipc_objects_count != nullptr;
  }
};

ParcelApi g_parcel;

// Parcel::enforceInterface(const char16_t*, size_t, IPCThreadState*): checks
// the request header and the interface name, and sets the calling thread's
// StrictMode policy from the header in libbinder.
using EnforceFn = bool (*)(const void*, const char16_t*, std::size_t, void*);
EnforceFn g_enforce = nullptr;
jclass g_boot = nullptr;
jmethodID g_handle = nullptr;
jmethodID g_object = nullptr;

template <typename Fn>
void bind(Fn& out, const char* name) {
  out = reinterpret_cast<Fn>(::dlsym(RTLD_DEFAULT, name));
}

void load_parcel_api() {
  // libbinder is a dependency of libandroid_runtime, already loaded.
  bind(g_parcel.write_object,
       "_ZN7android6Parcel11writeObjectERK18flat_binder_objectb");
  bind(g_parcel.read_object, "_ZNK7android6Parcel10readObjectEb");
  bind(g_parcel.write, "_ZN7android6Parcel5writeEPKvm");
  bind(g_parcel.write_fd, "_ZN7android6Parcel19writeFileDescriptorEib");
  bind(g_parcel.set_position, "_ZNK7android6Parcel15setDataPositionEm");
  bind(g_parcel.set_size, "_ZN7android6Parcel11setDataSizeEm");
  bind(g_parcel.ipc_data, "_ZNK7android6Parcel7ipcDataEv");
  bind(g_parcel.ipc_data_size, "_ZNK7android6Parcel11ipcDataSizeEv");
  bind(g_parcel.ipc_objects, "_ZNK7android6Parcel10ipcObjectsEv");
  bind(g_parcel.ipc_objects_count, "_ZNK7android6Parcel15ipcObjectsCountEv");
  bind(g_enforce,
       "_ZNK7android6Parcel16enforceInterfaceEPKDsmPNS_14IPCThreadStateE");
}

// Parcel.nativeEnforceInterface. The host's own then tells Java StrictMode of
// the caller's policy when it differs from the thread's, through a callback
// that only register_android_os_Binder resolves, which a4l does not call: a
// transaction from another a4l process aborted the runtime on its null method.
// libbinder's check is kept; the StrictMode policy stays in libbinder.
void enforce_interface(JNIEnv* env, jclass, jlong parcel, jstring name) {
  if (parcel == 0 || name == nullptr)
    return;
  const jsize len = env->GetStringLength(name);
  const jchar* chars = env->GetStringCritical(name, nullptr);
  if (chars == nullptr)
    return;  // OutOfMemoryError pending
  const bool ok = g_enforce(reinterpret_cast<const void*>(parcel),
                            reinterpret_cast<const char16_t*>(chars),
                            static_cast<std::size_t>(len), nullptr);
  env->ReleaseStringCritical(name, chars);
  if (!ok) {
    if (jclass se = env->FindClass("java/lang/SecurityException")) {
      env->ThrowNew(se, "Binder invocation to an incorrect interface");
      env->DeleteLocalRef(se);
    }
  }
}

flat_binder_object binder_object(std::uint64_t handle) {
  flat_binder_object obj;
  std::memset(&obj, 0, sizeof obj);
  obj.hdr.type = BINDER_TYPE_BINDER;
  obj.binder = 0;  // no libbinder reference: see the top of the file
  obj.cookie = handle;
  return obj;
}

// ── Parcel.nativeWriteStrongBinder / nativeReadStrongBinder ────────────────

void write_strong_binder(JNIEnv* e, jclass, jlong ptr, jobject binder) {
  if (ptr == 0)
    return;
  const jlong handle =
      binder != nullptr ? e->CallStaticLongMethod(g_boot, g_handle, binder) : 0;
  if (e->ExceptionCheck() == JNI_TRUE)
    return;  // the caller sees HostBootstrap's exception
  // A null binder is not listed among the objects, as libbinder writes one.
  g_parcel.write_object(reinterpret_cast<void*>(ptr),
                        binder_object(static_cast<std::uint64_t>(handle)),
                        handle != 0);
}

jobject read_strong_binder(JNIEnv* e, jclass, jlong ptr) {
  if (ptr == 0)
    return nullptr;
  // readObject finds a non-null object only where the Parcel lists one, so
  // bytes the app wrote itself do not read as a binder.
  const flat_binder_object* obj =
      g_parcel.read_object(reinterpret_cast<const void*>(ptr), false);
  if (obj == nullptr || obj->hdr.type != BINDER_TYPE_BINDER ||
      obj->binder != 0 || obj->cookie == 0)
    return nullptr;
  return e->CallStaticObjectMethod(g_boot, g_object,
                                   static_cast<jlong>(obj->cookie));
}

// ── BinderLink: a Parcel out ───────────────────────────────────────────────

// One array: `head` zero bytes for the caller's message head, then u32 size,
// the Parcel's bytes, u32 count and {u32 offset, u32 kind, u64 value} per
// object, little-endian. One JNI call and one copy of the bytes: a call on a
// Pi 4 spent about 25 us in the two calls and the copies this replaces.
jbyteArray parcel_flat(JNIEnv* e, jclass, jlong ptr, jint head) {
  const void* p = reinterpret_cast<const void*>(ptr);
  const std::size_t size = g_parcel.ipc_data_size(p);
  const std::size_t n = g_parcel.ipc_objects_count(p);
  if (head < 0 || head > 64 || size > kMaxLarge || n > kMaxObjects)
    return nullptr;
  const auto* offsets =
      reinterpret_cast<const binder_size_t*>(g_parcel.ipc_objects(p));
  const auto* data =
      reinterpret_cast<const std::uint8_t*>(g_parcel.ipc_data(p));
  const std::size_t total =
      static_cast<std::size_t>(head) + 4 + size + 4 + n * 16;
  jbyteArray out = e->NewByteArray(static_cast<jsize>(total));
  if (out == nullptr)
    return nullptr;  // OutOfMemoryError is pending
  // No JNI call and nothing that blocks until the release.
  auto* dst =
      static_cast<std::uint8_t*>(e->GetPrimitiveArrayCritical(out, nullptr));
  if (dst == nullptr)
    return nullptr;
  bool ok = true;
  std::uint8_t* w = dst + head;
  const auto u32 = static_cast<std::uint32_t>(size);
  std::memcpy(w, &u32, 4);
  w += 4;
  if (size > 0)
    std::memcpy(w, data, size);
  w += size;
  const auto count = static_cast<std::uint32_t>(n);
  std::memcpy(w, &count, 4);
  w += 4;
  for (std::size_t i = 0; i < n; ++i, w += 16) {
    const binder_size_t off = offsets[i];
    if (off > size || size - off < sizeof(flat_binder_object)) {
      ok = false;
      break;
    }
    flat_binder_object obj;
    std::memcpy(&obj, data + off, sizeof obj);
    std::uint32_t kind = kKindOther;
    std::uint64_t value = obj.hdr.type;
    if (obj.hdr.type == BINDER_TYPE_BINDER && obj.binder == 0) {
      kind = kKindBinder;
      value = obj.cookie;
    } else if (obj.hdr.type == BINDER_TYPE_FD) {
      kind = kKindFd;
      value = obj.handle;
    }
    const auto o32 = static_cast<std::uint32_t>(off);
    std::memcpy(w, &o32, 4);
    std::memcpy(w + 4, &kind, 4);
    std::memcpy(w + 8, &value, 8);
  }
  e->ReleasePrimitiveArrayCritical(out, dst, 0);
  if (!ok) {
    e->DeleteLocalRef(out);
    return nullptr;
  }
  return out;
}

// ── BinderLink: a Parcel in ────────────────────────────────────────────────

void close_fds_from(const std::vector<jlong>& objs, std::size_t first) {
  for (std::size_t i = first; i + 2 < objs.size(); i += 3) {
    if (objs[i + 1] == kKindFd)
      ::close(static_cast<int>(objs[i + 2]));
  }
}

// Builds the Parcel from msg[at, at + size) and {offset, kind, value}
// triples, kind 0 a binder handle and kind 1 a descriptor the Parcel then
// owns. Every descriptor is owned by this call: on a refusal each is closed.
jboolean parcel_fill(JNIEnv* e,
                     jclass,
                     jlong ptr,
                     jbyteArray msg,
                     jint at,
                     jint size_in,
                     jlongArray objs) {
  std::vector<jlong> o;
  if (objs != nullptr) {
    o.resize(static_cast<std::size_t>(e->GetArrayLength(objs)));
    if (!o.empty())
      e->GetLongArrayRegion(objs, 0, static_cast<jsize>(o.size()), o.data());
  }
  const jsize msg_len = msg != nullptr ? e->GetArrayLength(msg) : 0;
  const std::size_t size = size_in > 0 ? static_cast<std::size_t>(size_in) : 0;
  // Check everything before taking anything.
  bool ok = ptr != 0 && at >= 0 && size_in >= 0 && at <= msg_len &&
            msg_len - at >= size_in && o.size() % 3 == 0 &&
            o.size() / 3 <= kMaxObjects && size % 4 == 0 && size <= kMaxLarge;
  std::size_t end = 0;
  for (std::size_t i = 0; ok && i < o.size(); i += 3) {
    const jlong off = o[i];
    const jlong kind = o[i + 1];
    ok = off >= 0 && static_cast<std::size_t>(off) >= end && off % 4 == 0 &&
         static_cast<std::size_t>(off) <= size &&
         size - static_cast<std::size_t>(off) >= sizeof(flat_binder_object) &&
         ((kind == kKindBinder && o[i + 2] != 0) ||
          (kind == kKindFd && o[i + 2] >= 0));
    end = static_cast<std::size_t>(off) + sizeof(flat_binder_object);
  }
  if (!ok) {
    close_fds_from(o, 0);
    return JNI_FALSE;
  }
  // Kept between calls for messages that fit a datagram; a larger one gets
  // its own, so no thread holds on to the largest message it ever saw.
  thread_local std::vector<std::uint8_t> kept;
  std::vector<std::uint8_t> own;
  std::vector<std::uint8_t>& bytes = size <= kMaxInline ? kept : own;
  if (bytes.size() < size)
    bytes.resize(size);
  if (size > 0)
    e->GetByteArrayRegion(msg, at, static_cast<jsize>(size),
                          reinterpret_cast<jbyte*>(bytes.data()));
  void* p = reinterpret_cast<void*>(ptr);
  g_parcel.set_size(p, 0);
  g_parcel.set_position(p, 0);
  std::size_t pos = 0;
  for (std::size_t i = 0; i < o.size(); i += 3) {
    const auto off = static_cast<std::size_t>(o[i]);
    std::int32_t rc = 0;
    if (off > pos)
      rc = g_parcel.write(p, bytes.data() + pos, off - pos);
    if (rc == 0) {
      rc = o[i + 1] == kKindBinder
               ? g_parcel.write_object(
                     p, binder_object(static_cast<std::uint64_t>(o[i + 2])),
                     true)
               : g_parcel.write_fd(p, static_cast<int>(o[i + 2]), true);
      if (rc != 0 && o[i + 1] == kKindFd)
        ::close(static_cast<int>(o[i + 2]));
    }
    if (rc != 0) {
      close_fds_from(o, i + 3);
      return JNI_FALSE;
    }
    pos = off + sizeof(flat_binder_object);
  }
  if (size > pos && g_parcel.write(p, bytes.data() + pos, size - pos) != 0)
    return JNI_FALSE;
  g_parcel.set_position(p, 0);
  return JNI_TRUE;
}

// ── BinderLink: messages over the socket ───────────────────────────────────

int send_all(int sock,
             const void* head,
             std::size_t head_len,
             const void* body,
             std::size_t body_len,
             const std::vector<int>& fds) {
  iovec iov[2] = {{const_cast<void*>(head), head_len},
                  {const_cast<void*>(body), body_len}};
  msghdr msg{};
  msg.msg_iov = iov;
  msg.msg_iovlen = body_len > 0 ? 2 : 1;
  std::vector<std::uint8_t> control;
  if (!fds.empty()) {
    control.resize(CMSG_SPACE(sizeof(int) * fds.size()));
    msg.msg_control = control.data();
    msg.msg_controllen = control.size();
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
    std::memcpy(CMSG_DATA(c), fds.data(), sizeof(int) * fds.size());
  }
  for (;;) {
    if (::sendmsg(sock, &msg, MSG_NOSIGNAL) >= 0)
      return 0;
    if (errno != EINTR)
      return errno;
  }
}

// Sends one message with the descriptors (borrowed: the kernel duplicates
// them). Returns 0 or an errno.
jint link_send(JNIEnv* e, jclass, jint sock, jbyteArray msg, jintArray fds) {
  const std::size_t n = static_cast<std::size_t>(e->GetArrayLength(msg));
  std::vector<int> f;
  if (fds != nullptr) {
    f.resize(static_cast<std::size_t>(e->GetArrayLength(fds)));
    if (!f.empty())
      e->GetIntArrayRegion(fds, 0, static_cast<jsize>(f.size()),
                           reinterpret_cast<jint*>(f.data()));
  }
  if (f.size() > kMaxFds || n > kMaxLarge)
    return EMSGSIZE;
  // Kept between sends for messages that fit a datagram: a new buffer for
  // each showed in the Pi profile. A larger one gets its own.
  thread_local std::vector<std::uint8_t> kept;
  std::vector<std::uint8_t> own;
  std::vector<std::uint8_t>& body = n <= kMaxInline ? kept : own;
  if (body.size() < n)
    body.resize(n);
  if (n > 0)
    e->GetByteArrayRegion(msg, 0, static_cast<jsize>(n),
                          reinterpret_cast<jbyte*>(body.data()));
  if (n <= kMaxInline)
    return send_all(sock, &kFrameInline, sizeof kFrameInline, body.data(), n,
                    f);
  // Too large for one datagram: the message goes in a sealed memfd, sent
  // after the message's own descriptors.
  const int mfd = ::memfd_create("a4l-binder", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (mfd < 0)
    return errno;
  std::size_t done = 0;
  while (done < n) {
    const ssize_t w = ::write(mfd, body.data() + done, n - done);
    if (w < 0 && errno == EINTR)
      continue;
    if (w <= 0) {
      const int err = w < 0 ? errno : EIO;
      ::close(mfd);
      return err;
    }
    done += static_cast<std::size_t>(w);
  }
  if (::fcntl(mfd, F_ADD_SEALS, kSeals | F_SEAL_SEAL) != 0) {
    const int err = errno;
    ::close(mfd);
    return err;
  }
  struct {
    std::uint32_t frame;
    std::uint32_t pad;
    std::uint64_t len;
  } head{kFrameMemfd, 0, n};
  f.push_back(mfd);
  const int rc = send_all(sock, &head, sizeof head, nullptr, 0, f);
  ::close(mfd);
  return rc;
}

void close_all(const std::vector<int>& fds) {
  for (const int fd : fds)
    ::close(fd);
}

// Receives one message. Returns its bytes, with the descriptors it carried
// in fds_out ({count, fd...}); or null at the end of the stream (count 0) or
// on a message this end refuses (count -errno). The descriptors belong to
// the caller.
jbyteArray link_recv(JNIEnv* e, jclass, jint sock, jintArray fds_out) {
  thread_local std::vector<std::uint8_t> buf(kMaxInline + 16);
  std::uint8_t control[CMSG_SPACE(sizeof(int) * (kMaxFds + 1))];
  iovec iov{buf.data(), buf.size()};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof control;
  ssize_t got;
  do {
    got = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
  } while (got < 0 && errno == EINTR);
  std::vector<int> fds;
  for (cmsghdr* c = got >= 0 ? CMSG_FIRSTHDR(&msg) : nullptr; c != nullptr;
       c = CMSG_NXTHDR(&msg, c)) {
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
      continue;
    const std::size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    for (std::size_t i = 0; i < k; ++i) {
      int fd;
      std::memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
      fds.push_back(fd);
    }
  }
  const jint status_len = e->GetArrayLength(fds_out);
  auto refuse = [&](int err) -> jbyteArray {
    close_all(fds);
    const jint v = -err;
    e->SetIntArrayRegion(fds_out, 0, 1, &v);
    return nullptr;
  };
  if (got < 0)
    return refuse(errno);
  if (got == 0) {
    close_all(fds);
    const jint v = 0;
    e->SetIntArrayRegion(fds_out, 0, 1, &v);
    return nullptr;
  }
  if ((msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 ||
      static_cast<std::size_t>(got) < sizeof(std::uint32_t))
    return refuse(EMSGSIZE);
  std::uint32_t frame;
  std::memcpy(&frame, buf.data(), sizeof frame);
  const std::uint8_t* body = buf.data() + sizeof frame;
  std::size_t n = static_cast<std::size_t>(got) - sizeof frame;
  std::vector<std::uint8_t> large;
  if (frame == kFrameMemfd) {
    std::uint64_t len;
    if (n != 12 || fds.empty())
      return refuse(EPROTO);
    std::memcpy(&len, buf.data() + 8, sizeof len);
    const int mfd = fds.back();
    fds.pop_back();
    struct stat st{};
    const int seals = ::fcntl(mfd, F_GET_SEALS);
    bool ok = len <= kMaxLarge && seals >= 0 &&
              (static_cast<unsigned>(seals) & kSeals) == kSeals &&
              ::fstat(mfd, &st) == 0 &&
              static_cast<std::uint64_t>(st.st_size) == len;
    if (ok) {
      large.resize(static_cast<std::size_t>(len));
      std::size_t done = 0;
      while (ok && done < large.size()) {
        const ssize_t r = ::pread(mfd, large.data() + done, large.size() - done,
                                  static_cast<off_t>(done));
        if (r < 0 && errno == EINTR)
          continue;
        ok = r > 0;
        if (ok)
          done += static_cast<std::size_t>(r);
      }
    }
    ::close(mfd);
    if (!ok)
      return refuse(EPROTO);
    body = large.data();
    n = large.size();
  } else if (frame != kFrameInline) {
    return refuse(EPROTO);
  }
  if (fds.size() > kMaxFds ||
      fds.size() + 1 > static_cast<std::size_t>(status_len))
    return refuse(EMSGSIZE);
  jbyteArray out = e->NewByteArray(static_cast<jsize>(n));
  if (out == nullptr) {
    close_all(fds);
    return nullptr;  // OutOfMemoryError is pending
  }
  if (n > 0)
    e->SetByteArrayRegion(out, 0, static_cast<jsize>(n),
                          reinterpret_cast<const jbyte*>(body));
  std::vector<jint> status(fds.size() + 1);
  status[0] = static_cast<jint>(fds.size());
  for (std::size_t i = 0; i < fds.size(); ++i)
    status[i + 1] = fds[i];
  e->SetIntArrayRegion(fds_out, 0, static_cast<jsize>(status.size()),
                       status.data());
  return out;
}

void link_close(JNIEnv*, jclass, jint fd) {
  if (fd >= 0)
    ::close(fd);
}

// Wakes a thread blocked in link_recv on the socket: it sees the end of the
// stream.
void link_shutdown(JNIEnv*, jclass, jint fd) {
  if (fd >= 0)
    ::shutdown(fd, SHUT_RDWR);
}

void clear(JNIEnv* env) {
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
}

void register_parcel_natives(JNIEnv* env) {
  jclass parcel = env->FindClass("android/os/Parcel");
  if (parcel == nullptr) {
    clear(env);
    log::w(kTag, "Parcel binder natives not registered (no Parcel class)");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nativeWriteStrongBinder"),
       const_cast<char*>("(JLandroid/os/IBinder;)V"),
       reinterpret_cast<void*>(&write_strong_binder)},
      {const_cast<char*>("nativeReadStrongBinder"),
       const_cast<char*>("(J)Landroid/os/IBinder;"),
       reinterpret_cast<void*>(&read_strong_binder)},
  };
  if (env->RegisterNatives(parcel, m, 2) != JNI_OK) {
    clear(env);
    log::w(kTag, "Parcel binder natives not registered");
  }
  if (g_enforce != nullptr) {
    const JNINativeMethod e[] = {
        {const_cast<char*>("nativeEnforceInterface"),
         const_cast<char*>("(JLjava/lang/String;)V"),
         reinterpret_cast<void*>(&enforce_interface)},
    };
    if (env->RegisterNatives(parcel, e, 1) != JNI_OK) {
      clear(env);
      log::w(kTag, "Parcel.nativeEnforceInterface not replaced");
    }
  }
  env->DeleteLocalRef(parcel);
}

// Calls from other processes this thread is answering, one inside another.
thread_local int t_answering = 0;

void link_answering(JNIEnv*, jclass, jboolean on) {
  if (on != JNI_FALSE)
    ++t_answering;
  else if (t_answering > 0)
    --t_answering;
}

void register_link_natives(JNIEnv* env) {
  jclass link = env->FindClass("org/acl/internal/BinderLink");
  if (link == nullptr) {
    clear(env);
    return;  // no host layer: nothing links
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nParcelFlat"), const_cast<char*>("(JI)[B"),
       reinterpret_cast<void*>(&parcel_flat)},
      {const_cast<char*>("nParcelFill"), const_cast<char*>("(J[BII[J)Z"),
       reinterpret_cast<void*>(&parcel_fill)},
      {const_cast<char*>("nSend"), const_cast<char*>("(I[B[I)I"),
       reinterpret_cast<void*>(&link_send)},
      {const_cast<char*>("nRecv"), const_cast<char*>("(I[I)[B"),
       reinterpret_cast<void*>(&link_recv)},
      {const_cast<char*>("nClose"), const_cast<char*>("(I)V"),
       reinterpret_cast<void*>(&link_close)},
      {const_cast<char*>("nShutdown"), const_cast<char*>("(I)V"),
       reinterpret_cast<void*>(&link_shutdown)},
      {const_cast<char*>("nAnswering"), const_cast<char*>("(Z)V"),
       reinterpret_cast<void*>(&link_answering)},
  };
  if (env->RegisterNatives(link, m, sizeof m / sizeof m[0]) != JNI_OK) {
    clear(env);
    log::w(kTag, "BinderLink natives not registered");
  }
  env->DeleteLocalRef(link);
}

}  // namespace

bool binder_answering() noexcept {
  return t_answering > 0;
}

void register_binder_natives(JNIEnv* env) {
  load_parcel_api();
  jclass boot = env->FindClass("org/acl/internal/HostBootstrap");
  if (boot != nullptr) {
    g_boot = static_cast<jclass>(env->NewGlobalRef(boot));
    g_handle = env->GetStaticMethodID(g_boot, "binderHandle",
                                      "(Landroid/os/IBinder;)J");
    g_object = env->GetStaticMethodID(g_boot, "binderForHandle",
                                      "(J)Landroid/os/IBinder;");
    env->DeleteLocalRef(boot);
  }
  clear(env);
  if (!g_parcel.complete() || g_handle == nullptr || g_object == nullptr) {
    // The framework's own natives stay: a write of any IBinder then aborts
    // the VM, as it did before a4l bound these.
    log::w(kTag, "Parcel binder natives not registered (no {})",
           !g_parcel.complete() ? "libbinder Parcel symbols"
                                : "HostBootstrap handle methods");
    return;
  }
  register_parcel_natives(env);
  register_link_natives(env);
}

}  // namespace acl::runtime
