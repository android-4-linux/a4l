// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; unix(7), cmsg(3), recvmsg(2), and
// android.net.LocalSocket as the Android SDK documents it. The methods and
// what each throws follow AOSP frameworks/base LocalSocketImpl (Apache-2.0).
// No GPL-3.0 sources.
#include "runtime/local_socket_jni.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "log/log.h"

namespace acl::runtime {
namespace {

constexpr const char* kTag = "acl.localsocket";
// LocalSocketAddress.Namespace.
constexpr jint kAbstract = 0, kReserved = 1, kFilesystem = 2;
constexpr std::size_t kMaxFds = 64;          // in one message, as on Android
constexpr std::size_t kMaxRead = 64 * 1024;  // a read may return less

void throw_io(JNIEnv* env, int err) {
  if (env->ExceptionCheck() == JNI_TRUE)
    return;
  if (jclass c = env->FindClass("java/io/IOException"))
    env->ThrowNew(c, std::strerror(err));
}

void throw_new(JNIEnv* env, const char* cls) {
  if (jclass c = env->FindClass(cls))
    env->ThrowNew(c, nullptr);
}

jfieldID descriptor_field(JNIEnv* env) {
  jclass c = env->FindClass("java/io/FileDescriptor");
  if (c == nullptr)
    return nullptr;
  const jfieldID f = env->GetFieldID(c, "descriptor", "I");
  env->DeleteLocalRef(c);
  return f;
}

// The descriptor, or -1 with an exception pending.
int fd_of(JNIEnv* env, jobject desc) {
  if (desc == nullptr) {
    throw_new(env, "java/lang/NullPointerException");
    return -1;
  }
  const jfieldID f = descriptor_field(env);
  const int fd = f != nullptr ? env->GetIntField(desc, f) : -1;
  if (fd < 0)
    throw_io(env, EBADF);
  return fd;
}

// FNV-1a, 64 bits: a file name for a string, not a secret.
std::string hashed(const std::string& s) {
  std::uint64_t h = 14695981039346656037ULL;
  for (const char c : s) {
    h ^= static_cast<unsigned char>(c);
    h *= 1099511628211ULL;
  }
  return fmt::format("{:016x}", h);
}

// Makes `dir`, or takes the one there, when it is the user's own and closed to
// others.
bool own_dir(const std::string& dir) {
  if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
    return false;
  struct stat st{};
  if (::lstat(dir.c_str(), &st) != 0)
    return false;
  if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & 077) != 0) {
    errno = EACCES;
    return false;
  }
  return true;
}

// The file an abstract name is, or empty with errno set. The name is hashed:
// it may hold any character, and be longer than a path to it could.
std::string abstract_path(const std::string& name) {
  const char* run = std::getenv("XDG_RUNTIME_DIR");
  if (run == nullptr || *run != '/') {
    errno = EACCES;
    return {};
  }
  const char* data = std::getenv("XDG_DATA_HOME");
  const char* home = std::getenv("HOME");
  const std::string profile = data != nullptr && *data == '/'
                                  ? std::string(data)
                                  : std::string(home != nullptr ? home : "");
  std::string dir = run;
  for (const std::string& part :
       {std::string("a4l"), std::string("local"), hashed(profile)}) {
    dir += "/" + part;
    if (!own_dir(dir))
      return {};
  }
  return dir + "/" + hashed(name);
}

// A socket address for `path`. One too long for sun_path is reached through a
// descriptor of its directory, which `dir` holds until the call is done.
class Address {
 public:
  explicit Address(const std::string& path) {
    addr_.sun_family = AF_UNIX;
    std::string p = path;
    if (p.size() >= sizeof addr_.sun_path) {
      const std::size_t slash = p.rfind('/');
      if (slash != std::string::npos) {
        dir_ = ::open(p.substr(0, slash + 1).c_str(),
                      O_PATH | O_DIRECTORY | O_CLOEXEC);
        if (dir_ < 0) {
          err_ = errno;
          return;
        }
        p = "/proc/self/fd/" + std::to_string(dir_) + p.substr(slash);
      }
    }
    if (p.empty() || p.size() >= sizeof addr_.sun_path) {
      err_ = p.empty() ? EINVAL : ENAMETOOLONG;
      return;
    }
    std::memcpy(addr_.sun_path, p.c_str(), p.size() + 1);
  }
  ~Address() {
    if (dir_ >= 0)
      ::close(dir_);
  }
  Address(const Address&) = delete;
  Address& operator=(const Address&) = delete;

  int connect(int fd) const {
    if (err_ != 0)
      return err_;
    int r = 0;
    do {
      r = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr_),
                    sizeof addr_);
    } while (r != 0 && errno == EINTR);
    return r == 0 ? 0 : errno;
  }
  int bind(int fd) const {
    if (err_ != 0)
      return err_;
    return ::bind(fd, reinterpret_cast<const sockaddr*>(&addr_),
                  sizeof addr_) == 0
               ? 0
               : errno;
  }

 private:
  sockaddr_un addr_{};
  int dir_ = -1;
  int err_ = 0;
};

// Binds an abstract name's file. One left by a server that is gone is taken
// over: nothing answers on it. Under a lock, so that of two servers that find
// the same dead file the second does not remove the first one's new one.
int bind_abstract(int fd, const std::string& path) {
  const std::string lock_path = path + ".lock";
  const int lock = ::open(lock_path.c_str(),
                          O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (lock < 0)
    return errno;
  while (::flock(lock, LOCK_EX) != 0 && errno == EINTR) {
  }
  const Address a(path);
  int err = a.bind(fd);
  if (err == EADDRINUSE) {
    const int probe =
        ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    // Refused also by a server that has bound and does not listen yet: such a
    // one still has the name, and Java's LocalServerSocket listens at once.
    if (probe >= 0 && a.connect(probe) == ECONNREFUSED &&
        ::unlink(path.c_str()) == 0)
      err = a.bind(fd);
    if (probe >= 0)
      ::close(probe);
  }
  ::close(lock);
  return err;
}

void attach(JNIEnv* env, jobject desc, jstring name, jint space, bool server) {
  if (name == nullptr) {
    throw_new(env, "java/lang/NullPointerException");
    return;
  }
  const int fd = fd_of(env, desc);
  if (fd < 0)
    return;
  const char* chars = env->GetStringUTFChars(name, nullptr);
  if (chars == nullptr)
    return;
  const std::string n = chars;
  env->ReleaseStringUTFChars(name, chars);
  int err = 0;
  if (space == kAbstract) {
    const std::string path = abstract_path(n);
    if (path.empty())
      err = errno;
    else if (server)
      err = bind_abstract(fd, path);
    else
      err = Address(path).connect(fd);
    // No server has the name: refused, as an abstract address nobody has is.
    if (err == ENOENT)
      err = ECONNREFUSED;
  } else if (space == kFilesystem) {
    // The socket is for the app, as on Android, where no other one can enter
    // its data directory. A file in the way is not removed.
    err = server ? Address(n).bind(fd) : Address(n).connect(fd);
  } else if (space == kReserved) {
    // /dev/socket is init's: a4l has none of its daemons.
    err = server ? EACCES : ENOENT;
  } else {
    err = EINVAL;
  }
  if (err != 0)
    throw_io(env, err);
}

void JNICALL
connect_local(JNIEnv* env, jobject, jobject fd, jstring name, jint space) {
  attach(env, fd, name, space, false);
}
void JNICALL
bind_local(JNIEnv* env, jobject, jobject fd, jstring name, jint space) {
  attach(env, fd, name, space, true);
}

jobjectArray outbound(JNIEnv* env, jobject self) {
  jclass c = env->GetObjectClass(self);
  const jfieldID f = env->GetFieldID(c, "outboundFileDescriptors",
                                     "[Ljava/io/FileDescriptor;");
  env->DeleteLocalRef(c);
  return f != nullptr ? static_cast<jobjectArray>(env->GetObjectField(self, f))
                      : nullptr;
}

// Gives the descriptors a message brought to the Java side, which owns them
// from then on. False with an exception pending; what was not given is closed.
bool deliver_fds(JNIEnv* env, jobject self, const std::vector<int>& fds) {
  std::size_t given = 0;
  const auto done = [&](bool ok) {
    for (std::size_t i = given; i < fds.size(); ++i)
      ::close(fds[i]);
    return ok;
  };
  jclass fd_cls = env->FindClass("java/io/FileDescriptor");
  if (fd_cls == nullptr)
    return done(false);
  const jmethodID init = env->GetMethodID(fd_cls, "<init>", "()V");
  const jfieldID descriptor = descriptor_field(env);
  jobjectArray out =
      env->NewObjectArray(static_cast<jsize>(fds.size()), fd_cls, nullptr);
  if (init == nullptr || descriptor == nullptr || out == nullptr)
    return done(false);
  jclass c = env->GetObjectClass(self);
  const jfieldID f =
      env->GetFieldID(c, "inboundFileDescriptors", "[Ljava/io/FileDescriptor;");
  if (f == nullptr)
    return done(false);
  for (std::size_t i = 0; i < fds.size(); ++i) {
    jobject o = env->NewObject(fd_cls, init);
    if (o == nullptr)
      return done(false);
    env->SetIntField(o, descriptor, fds[i]);
    env->SetObjectArrayElement(out, static_cast<jsize>(i), o);
    env->DeleteLocalRef(o);
    given = i + 1;
  }
  env->SetObjectField(self, f, out);
  return done(env->ExceptionCheck() != JNI_TRUE);
}

// Bytes read, 0 at the end of the stream, -1 with an exception pending.
ssize_t read_some(JNIEnv* env,
                  jobject self,
                  int fd,
                  void* buf,
                  std::size_t len) {
  alignas(cmsghdr) std::array<char, CMSG_SPACE(kMaxFds * sizeof(int))> ctl{};
  iovec iov{buf, len};
  msghdr msg{};
  ssize_t n = 0;
  do {
    msg = msghdr{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl.data();
    msg.msg_controllen = ctl.size();
    n = ::recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
  } while (n < 0 && errno == EINTR);
  if (n < 0) {
    if (errno == EPIPE)
      return 0;
    throw_io(env, errno);
    return -1;
  }
  std::vector<int> fds;
  for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr;
       c = CMSG_NXTHDR(&msg, c)) {
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
      continue;
    const std::size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    const std::size_t had = fds.size();
    fds.resize(had + count);
    std::memcpy(fds.data() + had, CMSG_DATA(c), count * sizeof(int));
  }
  if (!fds.empty() && !deliver_fds(env, self, fds))
    return -1;
  return n;
}

// Writes all of it, the descriptors the app set with the first byte.
void write_all(JNIEnv* env,
               jobject self,
               int fd,
               const char* buf,
               std::size_t len) {
  std::vector<int> fds;
  if (jobjectArray out = outbound(env, self)) {
    const jsize n = env->GetArrayLength(out);
    if (static_cast<std::size_t>(n) > kMaxFds) {
      throw_io(env, EINVAL);
      return;
    }
    for (jsize i = 0; i < n; ++i) {
      jobject o = env->GetObjectArrayElement(out, i);
      const int one = fd_of(env, o);
      env->DeleteLocalRef(o);
      if (one < 0)
        return;
      fds.push_back(one);
    }
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    return;
  alignas(cmsghdr) std::array<char, CMSG_SPACE(kMaxFds * sizeof(int))> ctl{};
  while (len > 0) {
    iovec iov{const_cast<char*>(buf), len};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (!fds.empty()) {
      const std::size_t bytes = fds.size() * sizeof(int);
      msg.msg_control = ctl.data();
      msg.msg_controllen = CMSG_SPACE(bytes);
      cmsghdr* c = CMSG_FIRSTHDR(&msg);
      c->cmsg_level = SOL_SOCKET;
      c->cmsg_type = SCM_RIGHTS;
      c->cmsg_len = CMSG_LEN(bytes);
      std::memcpy(CMSG_DATA(c), fds.data(), bytes);
    }
    const ssize_t n = ::sendmsg(fd, &msg, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      throw_io(env, errno);
      return;
    }
    fds.clear();
    buf += n;
    len -= static_cast<std::size_t>(n);
  }
}

jint JNICALL read_one(JNIEnv* env, jobject self, jobject desc) {
  const int fd = fd_of(env, desc);
  if (fd < 0)
    return -1;
  unsigned char b = 0;
  return read_some(env, self, fd, &b, 1) == 1 ? b : -1;
}

// Whether [off, off + len) is in `array`, or an exception is pending.
bool in_range(JNIEnv* env, jbyteArray array, jint off, jint len) {
  if (array == nullptr) {
    throw_new(env, "java/lang/NullPointerException");
    return false;
  }
  if (off < 0 || len < 0 || len > env->GetArrayLength(array) - off) {
    throw_new(env, "java/lang/ArrayIndexOutOfBoundsException");
    return false;
  }
  return true;
}

// The bytes go through a buffer of a4l's: a read waits for the other side, and
// an array must not be held from the garbage collector for that long.
jint JNICALL read_array(JNIEnv* env,
                        jobject self,
                        jbyteArray array,
                        jint off,
                        jint len,
                        jobject desc) {
  if (!in_range(env, array, off, len))
    return -1;
  if (len == 0)
    return 0;
  const int fd = fd_of(env, desc);
  if (fd < 0)
    return -1;
  std::vector<jbyte> buf(std::min(static_cast<std::size_t>(len), kMaxRead));
  const ssize_t n = read_some(env, self, fd, buf.data(), buf.size());
  if (n <= 0)
    return -1;
  env->SetByteArrayRegion(array, off, static_cast<jsize>(n), buf.data());
  return static_cast<jint>(n);
}

void JNICALL write_one(JNIEnv* env, jobject self, jint b, jobject desc) {
  const int fd = fd_of(env, desc);
  const char c = static_cast<char>(b);
  if (fd >= 0)
    write_all(env, self, fd, &c, 1);
}

void JNICALL write_array(JNIEnv* env,
                         jobject self,
                         jbyteArray array,
                         jint off,
                         jint len,
                         jobject desc) {
  if (!in_range(env, array, off, len))
    return;
  const int fd = fd_of(env, desc);
  if (fd < 0 || len == 0)
    return;
  std::vector<jbyte> buf(static_cast<std::size_t>(len));
  env->GetByteArrayRegion(array, off, len, buf.data());
  write_all(env, self, fd, reinterpret_cast<const char*>(buf.data()),
            buf.size());
}

// The peer's uid as Android would have it. The host's says only which user of
// the machine it is, and the first user's, 1000, is Android's system: an app
// that lets the system in would let any program in. The app's own process has
// the app's uid; any other is nobody's.
jobject JNICALL peer_credentials(JNIEnv* env, jobject, jobject desc) {
  const int fd = fd_of(env, desc);
  if (fd < 0)
    return nullptr;
  ucred cred{};
  socklen_t size = sizeof cred;
  if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0) {
    throw_io(env, errno);
    return nullptr;
  }
  constexpr jint kNobody = 9999;  // Android's AID_NOBODY
  jint uid = kNobody;
  if (cred.pid == ::getpid()) {
    jclass process = env->FindClass("android/os/Process");
    const jmethodID my_uid =
        process != nullptr ? env->GetStaticMethodID(process, "myUid", "()I")
                           : nullptr;
    if (my_uid == nullptr)
      return nullptr;
    uid = env->CallStaticIntMethod(process, my_uid);
    if (env->ExceptionCheck() == JNI_TRUE)
      return nullptr;
  }
  jclass c = env->FindClass("android/net/Credentials");
  const jmethodID init =
      c != nullptr ? env->GetMethodID(c, "<init>", "(III)V") : nullptr;
  return init != nullptr
             ? env->NewObject(c, init, static_cast<jint>(cred.pid), uid, uid)
             : nullptr;
}

JNINativeMethod method(const char* name, const char* sig, void* fn) {
  return {const_cast<char*>(name), const_cast<char*>(sig), fn};
}

}  // namespace

bool register_local_socket_natives(JNIEnv* env) {
  jclass c = env->FindClass("android/net/LocalSocketImpl");
  if (c == nullptr) {
    env->ExceptionClear();
    return false;
  }
  const std::array<JNINativeMethod, 7> m{
      method("connectLocal", "(Ljava/io/FileDescriptor;Ljava/lang/String;I)V",
             reinterpret_cast<void*>(&connect_local)),
      method("bindLocal", "(Ljava/io/FileDescriptor;Ljava/lang/String;I)V",
             reinterpret_cast<void*>(&bind_local)),
      method("read_native", "(Ljava/io/FileDescriptor;)I",
             reinterpret_cast<void*>(&read_one)),
      method("readba_native", "([BIILjava/io/FileDescriptor;)I",
             reinterpret_cast<void*>(&read_array)),
      method("write_native", "(ILjava/io/FileDescriptor;)V",
             reinterpret_cast<void*>(&write_one)),
      method("writeba_native", "([BIILjava/io/FileDescriptor;)V",
             reinterpret_cast<void*>(&write_array)),
      method("getPeerCredentials_native",
             "(Ljava/io/FileDescriptor;)Landroid/net/Credentials;",
             reinterpret_cast<void*>(&peer_credentials))};
  const bool ok =
      env->RegisterNatives(c, m.data(), static_cast<jint>(m.size())) == JNI_OK;
  if (!ok) {
    env->ExceptionClear();
    log::w(kTag, "android.net.LocalSocketImpl's natives are not registered");
  }
  env->DeleteLocalRef(c);
  return ok;
}

}  // namespace acl::runtime
