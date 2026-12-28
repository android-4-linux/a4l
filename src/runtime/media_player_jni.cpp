// SPDX-License-Identifier: Apache-2.0
// Provenance: android.media.MediaPlayer native contract from AOSP
// frameworks/base/media/java/android/media/MediaPlayer.java (the
// Java-declared native method names and signatures and the event numbers) and
// the states and exceptions of AOSP frameworks/av/media/libmedia/
// mediaplayer.cpp and frameworks/base/media/jni/
// android_media_MediaPlayer.cpp. No GPL-3.0 sources.
#include "runtime/media_player_jni.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "audio/audio.h"
#include "log/log.h"
#include "media/sound_player.h"
#include "media/sound_reader.h"

namespace acl::runtime {
namespace {

using media::SoundPlayer;
using media::SoundReader;

constexpr std::string_view kTag = "acl.media.player";

// MediaPlayer.MEDIA_*, what postEventFromNative is told.
constexpr jint kPrepared = 1;
constexpr jint kPlaybackComplete = 2;
constexpr jint kSeekComplete = 4;
constexpr jint kError = 100;
constexpr jint kInfo = 200;
constexpr jint kStartedAsNext = 2;  // with kInfo
constexpr jint kInvalidOperation = -38;

constexpr const char* kIllegalState = "java/lang/IllegalStateException";
constexpr const char* kIllegalArgument = "java/lang/IllegalArgumentException";
constexpr const char* kIo = "java/io/IOException";

JavaVM* g_vm = nullptr;
jclass g_class = nullptr;
jmethodID g_post = nullptr;
jfieldID g_context = nullptr;
// Guards mNativeContext: release() may run while another thread calls.
std::mutex g_mu;

// The calling thread's, attached for as long as the thread lives where it was
// not: a player's own thread reads and reports many times.
JNIEnv* env_here() {
  struct Detach {
    bool attached = false;
    ~Detach() {
      if (attached)
        g_vm->DetachCurrentThread();
    }
  };
  thread_local Detach detach;
  JNIEnv* env = nullptr;
  if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK)
    return env;
  if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env),
                                        nullptr) != JNI_OK)
    return nullptr;
  detach.attached = true;
  return env;
}

// The app object's WeakReference, for as long as an event may use it.
struct Weak {
  Weak(JNIEnv* env, jobject weak) : ref(env->NewGlobalRef(weak)) {}
  ~Weak() {
    if (JNIEnv* env = env_here())
      env->DeleteGlobalRef(ref);
  }
  Weak(const Weak&) = delete;
  Weak& operator=(const Weak&) = delete;
  const jobject ref;
};

void post(const Weak& to, jint what, jint arg1 = 0, jint arg2 = 0) {
  JNIEnv* env = env_here();
  if (env == nullptr)
    return;
  env->CallStaticVoidMethod(g_class, g_post, to.ref, what, arg1, arg2, nullptr);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// android.media.MediaDataSource, which the app implements.
class AppSource : public media::ByteSource {
 public:
  AppSource(JNIEnv* env, jobject source) : source_(env->NewGlobalRef(source)) {
    jclass c = env->GetObjectClass(source);
    read_ = env->GetMethodID(c, "readAt", "(J[BII)I");
    size_ = env->GetMethodID(c, "getSize", "()J");
    env->DeleteLocalRef(c);
  }
  ~AppSource() override {
    if (JNIEnv* env = env_here()) {
      env->DeleteGlobalRef(source_);
      env->DeleteGlobalRef(array_);
    }
  }
  AppSource(const AppSource&) = delete;
  AppSource& operator=(const AppSource&) = delete;

  int read_at(std::int64_t at, std::uint8_t* out, int n) override {
    JNIEnv* env = env_here();
    if (env == nullptr)
      return -1;
    n = std::min(n, kArray);
    if (array_ == nullptr) {
      if (jbyteArray a = env->NewByteArray(kArray)) {
        array_ = static_cast<jbyteArray>(env->NewGlobalRef(a));
        env->DeleteLocalRef(a);
      }
    }
    if (array_ == nullptr)
      return failed(env);
    const jint r = env->CallIntMethod(source_, read_, jlong{at}, array_, 0, n);
    if (env->ExceptionCheck())
      return failed(env);
    if (r <= 0 || r > n)
      return r <= 0 ? 0 : -1;  // -1 is the end, for the app
    env->GetByteArrayRegion(array_, 0, r, reinterpret_cast<jbyte*>(out));
    return r;
  }
  std::int64_t size() override {
    JNIEnv* env = env_here();
    if (env == nullptr)
      return -1;
    const jlong n = env->CallLongMethod(source_, size_);
    return env->ExceptionCheck() ? failed(env) : n;
  }

 private:
  static constexpr int kArray = 32 * 1024;
  static int failed(JNIEnv* env) {
    env->ExceptionClear();
    return -1;
  }
  const jobject source_;
  jbyteArray array_ = nullptr;
  jmethodID read_ = nullptr;
  jmethodID size_ = nullptr;
};

enum class State { kIdle, kInitialized, kPrepared, kStopped, kError };

struct Player {
  std::mutex mu;  // for all but `weak` and `next`
  State state = State::kIdle;
  // What setDataSource was given: a file again for each prepare(), or the
  // app's own source, for one.
  int fd = -1;
  std::int64_t offset = 0;
  std::int64_t length = 0;
  std::unique_ptr<media::ByteSource> source;
  std::unique_ptr<SoundPlayer> sound;  // when prepared
  bool looping = false;
  float left = 1, right = 1;
  jint session = 0;
  std::shared_ptr<Weak> weak;
  // The player that starts when this one completes. Its own lock: the
  // player's thread reads it, and `mu` is held while that thread is joined.
  struct Next {
    std::mutex mu;
    std::weak_ptr<Player> player;
  };
  const std::shared_ptr<Next> next = std::make_shared<Next>();

  void clear();
};

void Player::clear() {
  sound.reset();
  source.reset();
  if (fd >= 0)
    ::close(fd);
  fd = -1;
  state = State::kIdle;
  looping = false;
}

void throw_new(JNIEnv* env, const char* cls, const char* why) {
  if (env->ExceptionCheck())
    return;
  if (jclass c = env->FindClass(cls)) {
    env->ThrowNew(c, why);
    env->DeleteLocalRef(c);
  }
}

std::shared_ptr<Player>* handle_locked(JNIEnv* env, jobject thiz) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return reinterpret_cast<std::shared_ptr<Player>*>(
      env->GetLongField(thiz, g_context));
}

std::shared_ptr<Player> found(JNIEnv* env, jobject thiz) {
  if (thiz == nullptr)
    return nullptr;
  const std::lock_guard<std::mutex> lk(g_mu);
  const auto* h = handle_locked(env, thiz);
  return h != nullptr ? *h : nullptr;
}

// The player, or null and IllegalStateException for a released one.
std::shared_ptr<Player> held(JNIEnv* env, jobject thiz) {
  std::shared_ptr<Player> p = found(env, thiz);
  if (!p)
    throw_new(env, kIllegalState, nullptr);
  return p;
}

// Runs `f` on the prepared player's sound. In another state Android throws
// nothing: the player is in error, which its listener is told.
template <typename F>
void with_sound(JNIEnv* env, jobject thiz, F&& f) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  {
    const std::lock_guard<std::mutex> lk(p->mu);
    if (p->sound) {
      f(*p->sound);
      return;
    }
    p->state = State::kError;
  }
  post(*p->weak, kError, kInvalidOperation);
}

void JNICALL MP_native_init(JNIEnv* env, jclass cls) {
  g_context = env->GetFieldID(cls, "mNativeContext", "J");
  if (g_context == nullptr)
    return;  // with the exception, which ends the class's initializer
  g_post = env->GetStaticMethodID(cls, "postEventFromNative",
                                  "(Ljava/lang/Object;IIILjava/lang/Object;)V");
  if (g_post == nullptr || env->GetJavaVM(&g_vm) != JNI_OK)
    return;
  g_class = static_cast<jclass>(env->NewGlobalRef(cls));
}

void JNICALL MP_setup(JNIEnv* env, jobject thiz, jobject weak, jobject) {
  auto p = std::make_shared<Player>();
  p->weak = std::make_shared<Weak>(env, weak);
  const std::lock_guard<std::mutex> lk(g_mu);
  auto* h = new std::shared_ptr<Player>(std::move(p));
  env->SetLongField(thiz, g_context, reinterpret_cast<jlong>(h));
}

void JNICALL MP_release(JNIEnv* env, jobject thiz) {
  std::unique_ptr<std::shared_ptr<Player>> h;
  {
    const std::lock_guard<std::mutex> lk(g_mu);
    h.reset(handle_locked(env, thiz));
    env->SetLongField(thiz, g_context, 0);
  }
  if (!h)
    return;
  Player& p = **h;
  const std::lock_guard<std::mutex> lk(p.mu);
  p.clear();
  p.state = State::kError;  // for a call that waited for the lock
}

void JNICALL MP_reset(JNIEnv* env, jobject thiz) {
  if (const std::shared_ptr<Player> p = held(env, thiz)) {
    const std::lock_guard<std::mutex> lk(p->mu);
    p->clear();
  }
}

void JNICALL MP_set_source_fd(JNIEnv* env,
                              jobject thiz,
                              jobject fd,
                              jlong offset,
                              jlong length) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  if (fd == nullptr) {
    throw_new(env, kIllegalArgument, nullptr);
    return;
  }
  int n = -1;
  if (jclass c = env->GetObjectClass(fd)) {
    if (jfieldID f = env->GetFieldID(c, "descriptor", "I"))
      n = env->GetIntField(fd, f);
    env->DeleteLocalRef(c);
  }
  if (env->ExceptionCheck())
    return;
  const std::lock_guard<std::mutex> lk(p->mu);
  if (p->state != State::kIdle) {
    throw_new(env, kIllegalState, nullptr);
    return;
  }
  if (!media::file_source(n, offset, length)) {
    throw_new(env, kIo, "setDataSource failed.");
    return;
  }
  p->fd = ::fcntl(n, F_DUPFD_CLOEXEC, 3);
  p->offset = offset;
  p->length = length;
  p->state = State::kInitialized;
}

void JNICALL MP_set_source_app(JNIEnv* env, jobject thiz, jobject source) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  if (source == nullptr) {
    throw_new(env, kIllegalArgument, nullptr);
    return;
  }
  const std::lock_guard<std::mutex> lk(p->mu);
  if (p->state != State::kIdle) {
    throw_new(env, kIllegalState, nullptr);
    return;
  }
  p->source = std::make_unique<AppSource>(env, source);
  p->state = State::kInitialized;
}

void JNICALL MP_set_source_address(JNIEnv* env,
                                   jobject thiz,
                                   jobject,
                                   jstring,
                                   jobjectArray,
                                   jobjectArray) {
  if (!held(env, thiz))
    return;
  log::w(kTag, "an app wants to play an address; a4l plays files here");
  throw_new(env, kIo, "setDataSource failed.");
}

enum class Prepared { kYes, kWrongState, kFailed };

Prepared prepare(const std::shared_ptr<Player>& p) {
  const std::lock_guard<std::mutex> lk(p->mu);
  if (p->state != State::kInitialized && p->state != State::kStopped)
    return Prepared::kWrongState;
  p->state = State::kError;
  std::unique_ptr<media::ByteSource> from =
      p->fd >= 0 ? media::file_source(p->fd, p->offset, p->length)
                 : std::move(p->source);
  std::string why;
  std::unique_ptr<SoundReader> reader =
      SoundReader::open(std::move(from), &why);
  if (!reader) {
    log::w(kTag, "prepare: {}", why);
    return Prepared::kFailed;
  }
  p->sound = SoundPlayer::create(
      std::move(reader), audio::make_sink(),
      [weak = p->weak, next = p->next](SoundPlayer::Event e) {
        if (e == SoundPlayer::Event::kSeeked) {
          post(*weak, kSeekComplete);
          return;
        }
        post(*weak, kPlaybackComplete);
        std::shared_ptr<Player> then;
        {
          const std::lock_guard<std::mutex> next_lk(next->mu);
          then = std::exchange(next->player, {}).lock();
        }
        if (then)  // MediaPlayer starts it when it is told
          post(*then->weak, kInfo, kStartedAsNext);
      });
  if (!p->sound) {
    log::w(kTag, "prepare: no sound output");
    return Prepared::kFailed;
  }
  p->sound->set_looping(p->looping);
  p->sound->set_volume(p->left, p->right);
  p->state = State::kPrepared;
  return Prepared::kYes;
}

void JNICALL MP_prepare(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  const Prepared r = prepare(p);
  if (r == Prepared::kWrongState)
    throw_new(env, kIllegalState, nullptr);
  else if (r == Prepared::kFailed)
    throw_new(env, kIo, "Prepare failed.");
}

// The file is opened here and not later: what is read of it is short, and the
// listener is told by a message all the same.
void JNICALL MP_prepare_async(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  const Prepared r = prepare(p);
  if (r == Prepared::kWrongState)
    throw_new(env, kIllegalState, nullptr);
  else if (r == Prepared::kYes)
    post(*p->weak, kPrepared);
  else
    post(*p->weak, kError, 1);  // MEDIA_ERROR_UNKNOWN
}

void JNICALL MP_start(JNIEnv* env, jobject thiz) {
  with_sound(env, thiz, [](SoundPlayer& s) { s.start(); });
}

void JNICALL MP_pause(JNIEnv* env, jobject thiz) {
  with_sound(env, thiz, [](SoundPlayer& s) { s.pause(); });
}

void JNICALL MP_stop(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  {
    const std::lock_guard<std::mutex> lk(p->mu);
    if (p->state == State::kStopped)
      return;
    if (p->sound) {
      p->sound.reset();
      p->state = State::kStopped;
      return;
    }
    p->state = State::kError;
  }
  post(*p->weak, kError, kInvalidOperation);
}

void JNICALL MP_seek(JNIEnv* env, jobject thiz, jlong ms, jint) {
  with_sound(env, thiz, [&](SoundPlayer& s) { s.seek(ms); });
}

jboolean JNICALL MP_is_playing(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return JNI_FALSE;
  const std::lock_guard<std::mutex> lk(p->mu);
  return p->sound && p->sound->playing() ? JNI_TRUE : JNI_FALSE;
}

jint JNICALL MP_position(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return 0;
  const std::lock_guard<std::mutex> lk(p->mu);
  return p->sound ? static_cast<jint>(p->sound->position_ms()) : 0;
}

jint JNICALL MP_duration(JNIEnv* env, jobject thiz) {
  jint ms = 0;
  with_sound(env, thiz,
             [&](SoundPlayer& s) { ms = static_cast<jint>(s.duration_ms()); });
  return ms;
}

void JNICALL MP_set_looping(JNIEnv* env, jobject thiz, jboolean on) {
  if (const std::shared_ptr<Player> p = held(env, thiz)) {
    const std::lock_guard<std::mutex> lk(p->mu);
    p->looping = on != JNI_FALSE;
    if (p->sound)
      p->sound->set_looping(p->looping);
  }
}

jboolean JNICALL MP_is_looping(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return JNI_FALSE;
  const std::lock_guard<std::mutex> lk(p->mu);
  return p->looping ? JNI_TRUE : JNI_FALSE;
}

void JNICALL MP_set_volume(JNIEnv* env, jobject thiz, jfloat l, jfloat r) {
  if (const std::shared_ptr<Player> p = held(env, thiz)) {
    const std::lock_guard<std::mutex> lk(p->mu);
    p->left = std::clamp(l, 0.F, 1.F);
    p->right = std::clamp(r, 0.F, 1.F);
    if (p->sound)
      p->sound->set_volume(p->left, p->right);
  }
}

void JNICALL MP_set_next(JNIEnv* env, jobject thiz, jobject other) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return;
  const std::shared_ptr<Player> then = found(env, other);
  if (other != nullptr && (!then || then == p)) {
    throw_new(env, kIllegalArgument, nullptr);
    return;
  }
  const std::lock_guard<std::mutex> lk(p->next->mu);
  p->next->player = then;
}

// A new object of `cls` by its constructor with no arguments, or null.
jobject made(JNIEnv* env, const char* cls) {
  jobject o = nullptr;
  if (jclass c = env->FindClass(cls)) {
    if (jmethodID init = env->GetMethodID(c, "<init>", "()V"))
      o = env->NewObject(c, init);
    env->DeleteLocalRef(c);
  }
  return o;
}

// PlaybackParams' value by its getter, which throws where it was not set.
bool other_than_one(JNIEnv* env, jobject params, const char* getter) {
  jclass c = env->GetObjectClass(params);
  const jmethodID get = env->GetMethodID(c, getter, "()F");
  env->DeleteLocalRef(c);
  const jfloat v = get != nullptr ? env->CallFloatMethod(params, get) : 1.F;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  return v != 1.F;
}

void JNICALL MP_set_params(JNIEnv* env, jobject thiz, jobject params) {
  if (!held(env, thiz))
    return;
  if (params == nullptr || other_than_one(env, params, "getSpeed") ||
      other_than_one(env, params, "getPitch")) {
    log::w(kTag, "an app wants another speed or pitch; not done");
    throw_new(env, kIllegalArgument, nullptr);
  }
}

jobject JNICALL MP_params(JNIEnv* env, jobject thiz) {
  if (!held(env, thiz))
    return nullptr;
  jobject o = made(env, "android/media/PlaybackParams");
  if (o == nullptr)
    return nullptr;
  jclass c = env->GetObjectClass(o);
  for (const char* set : {"setSpeed", "setPitch"}) {
    const jmethodID m =
        env->GetMethodID(c, set, "(F)Landroid/media/PlaybackParams;");
    if (m == nullptr)
      return nullptr;
    env->CallObjectMethod(o, m, 1.F);
  }
  return o;
}

void JNICALL MP_set_sync(JNIEnv*, jobject, jobject) {}
jobject JNICALL MP_sync(JNIEnv* env, jobject) {
  return made(env, "android/media/SyncParams");
}

// getTrackInfo and its like: an empty list.
jint JNICALL MP_invoke(JNIEnv* env, jobject, jobject, jobject reply) {
  if (reply == nullptr)
    return 0;
  jclass c = env->GetObjectClass(reply);
  const jmethodID write = env->GetMethodID(c, "writeInt", "(I)V");
  const jmethodID rewind = env->GetMethodID(c, "setDataPosition", "(I)V");
  if (write != nullptr && rewind != nullptr) {
    env->CallVoidMethod(reply, write, 0);
    env->CallVoidMethod(reply, rewind, 0);
  }
  env->DeleteLocalRef(c);
  return 0;
}

std::atomic<jint> g_next_session{60000};

void JNICALL MP_nothing(JNIEnv*, jobject) {}
void JNICALL MP_nothing_int(JNIEnv*, jobject, jint) {}
void JNICALL MP_nothing_long(JNIEnv*, jobject, jlong) {}
void JNICALL MP_nothing_float(JNIEnv*, jobject, jfloat) {}
void JNICALL MP_nothing_bool(JNIEnv*, jobject, jboolean) {}
void JNICALL MP_no_surface(JNIEnv*, jobject, jobject) {}
jint JNICALL MP_zero(JNIEnv*, jobject) {
  return 0;
}
jint JNICALL MP_music(JNIEnv*, jobject) {
  return 3;  // AudioManager.STREAM_MUSIC
}
jint JNICALL MP_session(JNIEnv* env, jobject thiz) {
  const std::shared_ptr<Player> p = held(env, thiz);
  if (!p)
    return 0;
  const std::lock_guard<std::mutex> lk(p->mu);
  if (p->session == 0)
    p->session = g_next_session.fetch_add(1, std::memory_order_relaxed);
  return p->session;
}
void JNICALL MP_set_session(JNIEnv* env, jobject thiz, jint session) {
  if (const std::shared_ptr<Player> p = held(env, thiz)) {
    const std::lock_guard<std::mutex> lk(p->mu);
    p->session = session;
  }
}
jobject JNICALL MP_null(JNIEnv*, jobject) {
  return nullptr;
}
jboolean JNICALL MP_set_parameter(JNIEnv*, jobject, jint, jobject) {
  return JNI_TRUE;
}
jint JNICALL MP_filter(JNIEnv*, jobject, jobject) {
  return 0;
}
jboolean JNICALL MP_metadata(JNIEnv*, jobject, jboolean, jboolean, jobject) {
  return JNI_FALSE;
}
jint JNICALL MP_battery(JNIEnv*, jclass, jobject) {
  return 0;
}
jint JNICALL MP_retransmit(JNIEnv*, jobject, jstring, jint) {
  return kInvalidOperation;
}
jint JNICALL MP_shape(JNIEnv*, jobject, jobject, jobject) {
  return kInvalidOperation;
}
jobject JNICALL MP_shape_state(JNIEnv*, jobject, jint) {
  return nullptr;
}
jboolean JNICALL MP_set_device(JNIEnv*, jobject, jint) {
  return JNI_FALSE;
}

}  // namespace

void register_media_player_natives(JNIEnv* env) {
  jclass cls = env->FindClass("android/media/MediaPlayer");
  if (cls == nullptr) {
    env->ExceptionClear();
    return;
  }
  struct Method {
    const char* name;
    const char* sig;
    void* fn;
  };
  // NOLINTBEGIN(bugprone-casting-through-void)
#define MP(name, sig, fn)                  \
  {                                        \
    name, sig, reinterpret_cast<void*>(fn) \
  }
  const Method methods[] = {
      MP("native_init", "()V", MP_native_init),
      MP("native_setup", "(Ljava/lang/Object;Landroid/os/Parcel;)V", MP_setup),
      MP("native_finalize", "()V", MP_release),
      MP("_release", "()V", MP_release),
      MP("_reset", "()V", MP_reset),
      MP("_setDataSource", "(Ljava/io/FileDescriptor;JJ)V", MP_set_source_fd),
      MP("_setDataSource", "(Landroid/media/MediaDataSource;)V",
         MP_set_source_app),
      MP("nativeSetDataSource",
         "(Landroid/os/IBinder;Ljava/lang/String;[Ljava/lang/String;"
         "[Ljava/lang/String;)V",
         MP_set_source_address),
      MP("_prepare", "()V", MP_prepare),
      MP("prepareAsync", "()V", MP_prepare_async),
      MP("_start", "()V", MP_start),
      MP("_pause", "()V", MP_pause),
      MP("_stop", "()V", MP_stop),
      MP("_seekTo", "(JI)V", MP_seek),
      MP("isPlaying", "()Z", MP_is_playing),
      MP("getCurrentPosition", "()I", MP_position),
      MP("getDuration", "()I", MP_duration),
      MP("setLooping", "(Z)V", MP_set_looping),
      MP("isLooping", "()Z", MP_is_looping),
      MP("_setVolume", "(FF)V", MP_set_volume),
      MP("setNextMediaPlayer", "(Landroid/media/MediaPlayer;)V", MP_set_next),
      MP("setPlaybackParams", "(Landroid/media/PlaybackParams;)V",
         MP_set_params),
      MP("getPlaybackParams", "()Landroid/media/PlaybackParams;", MP_params),
      MP("setSyncParams", "(Landroid/media/SyncParams;)V", MP_set_sync),
      MP("getSyncParams", "()Landroid/media/SyncParams;", MP_sync),
      MP("native_invoke", "(Landroid/os/Parcel;Landroid/os/Parcel;)I",
         MP_invoke),
      MP("_setVideoSurface", "(Landroid/view/Surface;)V", MP_no_surface),
      MP("getVideoWidth", "()I", MP_zero),
      MP("getVideoHeight", "()I", MP_zero),
      MP("_notifyAt", "(J)V", MP_nothing_long),
      MP("_setAudioStreamType", "(I)V", MP_nothing_int),
      MP("_getAudioStreamType", "()I", MP_music),
      MP("setParameter", "(ILandroid/os/Parcel;)Z", MP_set_parameter),
      MP("native_setAudioSessionId", "(I)V", MP_set_session),
      MP("getAudioSessionId", "()I", MP_session),
      MP("attachAuxEffect", "(I)V", MP_nothing_int),
      MP("_setAuxEffectSendLevel", "(F)V", MP_nothing_float),
      MP("native_getMetrics", "()Landroid/os/PersistableBundle;", MP_null),
      MP("native_setMetadataFilter", "(Landroid/os/Parcel;)I", MP_filter),
      MP("native_getMetadata", "(ZZLandroid/os/Parcel;)Z", MP_metadata),
      MP("native_pullBatteryData", "(Landroid/os/Parcel;)I", MP_battery),
      MP("native_setRetransmitEndpoint", "(Ljava/lang/String;I)I",
         MP_retransmit),
      MP("native_applyVolumeShaper",
         "(Landroid/media/VolumeShaper$Configuration;"
         "Landroid/media/VolumeShaper$Operation;)I",
         MP_shape),
      MP("native_getVolumeShaperState", "(I)Landroid/media/VolumeShaper$State;",
         MP_shape_state),
      MP("native_setOutputDevice", "(I)Z", MP_set_device),
      MP("native_getRoutedDeviceId", "()I", MP_zero),
      MP("native_enableDeviceCallback", "(Z)V", MP_nothing_bool),
      MP("_releaseDrm", "()V", MP_nothing),
  };
#undef MP
  // NOLINTEND(bugprone-casting-through-void)
  int bound = 0;
  for (const Method& m : methods) {
    const JNINativeMethod nm{const_cast<char*>(m.name),
                             const_cast<char*>(m.sig), m.fn};
    if (env->RegisterNatives(cls, &nm, 1) == JNI_OK) {
      ++bound;
    } else {
      env->ExceptionClear();
      log::w(kTag, "MediaPlayer: could not register {}", m.name);
    }
  }
  log::i(kTag, "android.media.MediaPlayer natives registered ({} of {})", bound,
         std::size(methods));
  env->DeleteLocalRef(cls);
}

}  // namespace acl::runtime
