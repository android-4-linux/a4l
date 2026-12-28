// SPDX-License-Identifier: Apache-2.0
// Provenance: android.media.MediaRecorder native contract from AOSP
// frameworks/base/media/java/android/media/MediaRecorder.java (the
// Java-declared native method names and signatures, the parameter names and
// the event numbers) and the states and exceptions of AOSP
// frameworks/av/media/libmedia/mediarecorder.cpp and
// frameworks/base/media/jni/android_media_MediaRecorder.cpp. No GPL-3.0
// sources.
#include "runtime/media_recorder_jni.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "audio/audio_record.h"
#include "log/log.h"
#include "media/audio_file_writer.h"
#include "media/file_recorder.h"

namespace acl::runtime {
namespace {

using media::AudioFileConfig;
using media::AudioFileWriter;
using media::FileRecorder;

constexpr std::string_view kTag = "acl.media.recorder";

// MediaRecorder.OutputFormat
constexpr jint kFormat3gp = 1;
constexpr jint kFormatMpeg4 = 2;
constexpr jint kFormatAdts = 6;
constexpr jint kFormatWebm = 9;
constexpr jint kFormatOgg = 11;
// MediaRecorder.AudioEncoder
constexpr jint kEncoderAac = 3;
constexpr jint kEncoderVorbis = 6;
constexpr jint kEncoderOpus = 7;
// MediaRecorder.EventHandler, and what it is told
constexpr jint kEventError = 1;
constexpr jint kEventInfo = 2;
constexpr jint kUnknown = 1;
constexpr jint kMaxDurationReached = 800;
constexpr jint kMaxSizeReached = 801;

constexpr const char* kIllegalState = "java/lang/IllegalStateException";
constexpr const char* kRuntime = "java/lang/RuntimeException";
constexpr const char* kIo = "java/io/IOException";

JavaVM* g_vm = nullptr;
jclass g_class = nullptr;
jmethodID g_post = nullptr;
jfieldID g_context = nullptr;
// Guards mNativeContext: release() may run while another thread calls.
std::mutex g_mu;

enum class State { kIdle, kInitialized, kConfigured, kPrepared, kRecording };

struct Recorder {
  std::mutex mu;  // for all but `weak`
  State state = State::kIdle;
  bool failed = false;  // until reset()
  bool source = false;
  std::optional<jint> encoder;
  jint format = 0;
  // What Android records with where the app does not say.
  int rate = 8000;
  int channels = 1;
  int bit_rate = 12200;
  std::int64_t max_ms = 0;
  std::int64_t max_bytes = 0;
  bool privacy = false;
  int fd = -1;
  std::unique_ptr<FileRecorder> run;
  jobject weak = nullptr;  // a global ref to the app object's WeakReference

  // As new, and the file closed.
  void clear() {
    run.reset();
    if (fd >= 0)
      ::close(fd);
    fd = -1;
    state = State::kIdle;
    failed = source = privacy = false;
    encoder.reset();
    format = 0;
    rate = 8000;
    channels = 1;
    bit_rate = 12200;
    max_ms = max_bytes = 0;
  }
};

void throw_new(JNIEnv* env, const char* cls, const char* why) {
  if (env->ExceptionCheck())
    return;
  if (jclass c = env->FindClass(cls)) {
    env->ThrowNew(c, why);
    env->DeleteLocalRef(c);
  }
}

std::shared_ptr<Recorder>* handle_locked(JNIEnv* env, jobject thiz) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return reinterpret_cast<std::shared_ptr<Recorder>*>(
      env->GetLongField(thiz, g_context));
}

// The recorder, or null and IllegalStateException for a released one.
std::shared_ptr<Recorder> held(JNIEnv* env, jobject thiz) {
  {
    const std::lock_guard<std::mutex> lk(g_mu);
    if (const auto* h = handle_locked(env, thiz))
      return *h;
  }
  throw_new(env, kIllegalState, "the MediaRecorder was released");
  return nullptr;
}

// Runs `f`, which returns whether the state allows the call, on the recorder.
template <typename F>
void in_state(JNIEnv* env, jobject thiz, F&& f) {
  const std::shared_ptr<Recorder> r = held(env, thiz);
  if (!r)
    return;
  const std::lock_guard<std::mutex> lk(r->mu);
  if (r->failed || !f(*r))
    throw_new(env, kIllegalState, nullptr);
}

void on_event(jobject weak, FileRecorder::Event e) {
  JNIEnv* env = nullptr;
  if (g_vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr) !=
      JNI_OK)
    return;
  const bool failed = e == FileRecorder::Event::kFailed;
  const jint what = failed ? kUnknown
                    : e == FileRecorder::Event::kMaxDuration
                        ? kMaxDurationReached
                        : kMaxSizeReached;
  env->CallStaticVoidMethod(g_class, g_post, weak,
                            failed ? kEventError : kEventInfo, what, 0,
                            nullptr);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  g_vm->DetachCurrentThread();
}

// The class's initializer calls it. Its fields are looked up here and not when
// the natives are registered: a lookup initializes the class.
void JNICALL MR_native_init(JNIEnv* env, jclass cls) {
  g_context = env->GetFieldID(cls, "mNativeContext", "J");
  if (g_context == nullptr)
    return;  // with the exception, which ends the initializer
  g_post = env->GetStaticMethodID(cls, "postEventFromNative",
                                  "(Ljava/lang/Object;IIILjava/lang/Object;)V");
  if (g_post == nullptr || env->GetJavaVM(&g_vm) != JNI_OK)
    return;
  g_class = static_cast<jclass>(env->NewGlobalRef(cls));
}

void JNICALL
MR_setup(JNIEnv* env, jobject thiz, jobject weak, jstring, jobject) {
  auto r = std::make_shared<Recorder>();
  r->weak = env->NewGlobalRef(weak);
  const std::lock_guard<std::mutex> lk(g_mu);
  auto* h = new std::shared_ptr<Recorder>(std::move(r));
  env->SetLongField(thiz, g_context, reinterpret_cast<jlong>(h));
}

void JNICALL MR_release(JNIEnv* env, jobject thiz) {
  std::unique_ptr<std::shared_ptr<Recorder>> h;
  {
    const std::lock_guard<std::mutex> lk(g_mu);
    h.reset(handle_locked(env, thiz));
    env->SetLongField(thiz, g_context, 0);
  }
  if (!h)
    return;
  Recorder& r = **h;
  const std::lock_guard<std::mutex> lk(r.mu);
  r.clear();  // its thread, which uses `weak`, has ended
  env->DeleteGlobalRef(r.weak);
  r.weak = nullptr;
  r.failed = true;  // for a call that waited for the lock
}

void JNICALL MR_reset(JNIEnv* env, jobject thiz) {
  if (const std::shared_ptr<Recorder> r = held(env, thiz)) {
    const std::lock_guard<std::mutex> lk(r->mu);
    if (r->weak != nullptr)
      r->clear();
  }
}

void JNICALL MR_set_audio_source(JNIEnv* env, jobject thiz, jint) {
  in_state(env, thiz, [](Recorder& r) {
    if (r.source || (r.state != State::kIdle && r.state != State::kInitialized))
      return false;
    r.source = true;
    r.state = State::kInitialized;
    return true;
  });
}

void JNICALL MR_set_video_source(JNIEnv* env, jobject thiz, jint) {
  if (!held(env, thiz))
    return;
  log::w(kTag, "an app wants to record a video, which a4l does not do yet");
  throw_new(env, kRuntime, "setVideoSource failed.");
}

void JNICALL MR_set_output_format(JNIEnv* env, jobject thiz, jint format) {
  in_state(env, thiz, [&](Recorder& r) {
    if (r.state != State::kInitialized)
      return false;
    r.format = format;
    r.state = State::kConfigured;
    return true;
  });
}

void JNICALL MR_set_audio_encoder(JNIEnv* env, jobject thiz, jint encoder) {
  in_state(env, thiz, [&](Recorder& r) {
    if (r.state != State::kConfigured || !r.source || r.encoder)
      return false;
    r.encoder = encoder;
    return true;
  });
}

// Before prepare(), as all the settings below are.
bool settable(const Recorder& r) {
  return r.state != State::kPrepared && r.state != State::kRecording;
}

void JNICALL MR_set_parameter(JNIEnv* env, jobject thiz, jstring pair) {
  if (pair == nullptr) {
    throw_new(env, "java/lang/IllegalArgumentException", nullptr);
    return;
  }
  const char* chars = env->GetStringUTFChars(pair, nullptr);
  if (chars == nullptr)
    return;
  const std::string text(chars);
  env->ReleaseStringUTFChars(pair, chars);
  const std::size_t eq = text.find('=');
  const std::string key = text.substr(0, eq);
  int value = 0;
  if (eq != std::string::npos)
    std::from_chars(text.data() + eq + 1, text.data() + text.size(), value);
  bool good = true;
  in_state(env, thiz, [&](Recorder& r) {
    if (!settable(r))
      return false;
    if (key == "audio-param-sampling-rate") {
      if ((good = value > 0))
        r.rate = value;
    } else if (key == "audio-param-number-of-channels") {
      if ((good = value == 1 || value == 2))
        r.channels = value;
    } else if (key == "audio-param-encoding-bitrate") {
      if ((good = value > 0))
        r.bit_rate = value;
    }
    // The rest is for a video, or a place to write into the file: not kept.
    return true;
  });
  if (!good)
    throw_new(env, kRuntime, "setParameter failed.");
}

void JNICALL MR_set_max_duration(JNIEnv* env, jobject thiz, jint ms) {
  in_state(env, thiz, [&](Recorder& r) {
    r.max_ms = std::max(ms, 0);
    return settable(r);
  });
}

void JNICALL MR_set_max_size(JNIEnv* env, jobject thiz, jlong bytes) {
  in_state(env, thiz, [&](Recorder& r) {
    r.max_bytes = std::max<jlong>(bytes, 0);
    return settable(r);
  });
}

void JNICALL MR_set_output_file(JNIEnv* env, jobject thiz, jobject fd) {
  if (fd == nullptr) {
    throw_new(env, "java/lang/IllegalArgumentException", nullptr);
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
  bool good = true;
  in_state(env, thiz, [&](Recorder& r) {
    if (r.state != State::kConfigured || r.fd >= 0)
      return false;
    r.fd = ::fcntl(n, F_DUPFD_CLOEXEC, 3);
    good = r.fd >= 0;
    return true;
  });
  if (!good)
    throw_new(env, kIo, "setOutputFile failed.");
}

void JNICALL MR_set_next_output_file(JNIEnv* env, jobject thiz, jobject) {
  if (held(env, thiz))
    throw_new(env, kIo, "setNextOutputFile failed.");
}

// What to write for what the app asked. AMR, which FFmpeg only reads, is AAC
// here in the files that can hold it, and so is HE-AAC, whose encoders are not
// free to ship: every player that opens those files plays AAC.
std::optional<AudioFileConfig> config_of(const Recorder& r) {
  AudioFileConfig c;
  c.channels = r.channels;
  c.bit_rate = r.bit_rate;
  const jint e = r.encoder.value_or(0);
  if (e == kEncoderVorbis)
    return std::nullopt;
  const bool opus = e == kEncoderOpus;
  switch (r.format) {
    case 0:
    case kFormat3gp:
      c.file = AudioFileConfig::File::k3gp;
      break;
    case kFormatMpeg4:
      c.file = AudioFileConfig::File::kMp4;
      break;
    case kFormatAdts:
      c.file = AudioFileConfig::File::kAdts;
      break;
    case kFormatOgg:
      c.file = AudioFileConfig::File::kOgg;
      break;
    case kFormatWebm:
      c.file = AudioFileConfig::File::kWebm;
      break;
    default:
      return std::nullopt;
  }
  const bool opus_file = r.format == kFormatOgg || r.format == kFormatWebm;
  if (opus != opus_file)
    return std::nullopt;
  c.codec = opus ? AudioFileConfig::Codec::kOpus : AudioFileConfig::Codec::kAac;
  c.sample_rate = AudioFileWriter::rate_for(c.codec, r.rate);
  // A rate AMR has, and AAC does not sound well at.
  if (!opus && e != kEncoderAac)
    c.bit_rate = std::max(c.bit_rate, 16000 * c.channels);
  return c;
}

void JNICALL MR_prepare(JNIEnv* env, jobject thiz) {
  bool good = false;
  in_state(env, thiz, [&](Recorder& r) {
    if (r.state != State::kConfigured || !r.source || !r.encoder)
      return false;
    std::string why = "not a format a4l records in";
    const std::optional<AudioFileConfig> c = config_of(r);
    std::unique_ptr<AudioFileWriter> writer;
    if (c)
      writer = AudioFileWriter::create(*c, r.fd, &why);
    if (writer) {
      audio::Recorder::Config in;
      in.sample_rate = c->sample_rate;
      in.channels = c->channels;
      in.capacity_frames = c->sample_rate / 2;
      auto from = std::make_unique<audio::Recorder>(in, audio::make_source());
      if (from->ok()) {
        FileRecorder::Limits limits;
        if (r.max_ms > 0)
          limits.frames =
              std::max<std::int64_t>(r.max_ms * c->sample_rate / 1000, 1);
        limits.bytes = r.max_bytes;
        r.run = std::make_unique<FileRecorder>(
            std::move(from), std::move(writer), limits,
            [weak = r.weak](FileRecorder::Event e) { on_event(weak, e); });
        r.state = State::kPrepared;
        good = true;
      } else {
        why = "the microphone did not open";
      }
    }
    if (!good) {
      log::w(kTag, "prepare: {} (format {}, encoder {}, {} Hz, {} ch)", why,
             r.format, *r.encoder, r.rate, r.channels);
      r.failed = true;
    }
    return true;
  });
  // in_state has thrown where the state was wrong.
  if (!good)
    throw_new(env, kIo, "prepare failed.");
}

void JNICALL MR_start(JNIEnv* env, jobject thiz) {
  in_state(env, thiz, [](Recorder& r) {
    if (r.state != State::kPrepared)
      return false;
    r.run->start();
    r.state = State::kRecording;
    return true;
  });
}

void JNICALL MR_stop(JNIEnv* env, jobject thiz) {
  bool good = true;
  in_state(env, thiz, [&](Recorder& r) {
    if (r.state != State::kRecording)
      return false;
    good = r.run->stop();
    r.clear();
    r.failed = !good;
    return true;
  });
  if (!good)
    throw_new(env, kRuntime, "stop failed.");
}

void JNICALL MR_pause(JNIEnv* env, jobject thiz) {
  in_state(env, thiz, [](Recorder& r) {
    if (r.state != State::kRecording)
      return false;
    r.run->pause();
    return true;
  });
}

void JNICALL MR_resume(JNIEnv* env, jobject thiz) {
  in_state(env, thiz, [](Recorder& r) {
    if (r.state != State::kRecording)
      return false;
    r.run->resume();
    return true;
  });
}

jint JNICALL MR_max_amplitude(JNIEnv* env, jobject thiz) {
  jint peak = 0;
  in_state(env, thiz, [&](Recorder& r) {
    if (r.run)
      peak = r.run->max_amplitude();
    return true;
  });
  return peak;
}

void JNICALL MR_set_privacy(JNIEnv* env, jobject thiz, jboolean on) {
  in_state(env, thiz, [&](Recorder& r) {
    r.privacy = on != JNI_FALSE;
    return settable(r);
  });
}

jboolean JNICALL MR_is_privacy(JNIEnv* env, jobject thiz) {
  bool on = false;
  in_state(env, thiz, [&](Recorder& r) {
    on = r.privacy;
    return true;
  });
  return on ? JNI_TRUE : JNI_FALSE;
}

// For a video, which setVideoSource refuses.
void JNICALL MR_no_camera(JNIEnv*, jobject, jobject) {}
void JNICALL MR_no_int(JNIEnv* env, jobject, jint) {
  throw_new(env, kIllegalState, nullptr);
}
void JNICALL MR_no_size(JNIEnv* env, jobject, jint, jint) {
  throw_new(env, kIllegalState, nullptr);
}
jobject JNICALL MR_no_surface(JNIEnv* env, jobject) {
  throw_new(env, kIllegalState, nullptr);
  return nullptr;
}
void JNICALL MR_no_input_surface(JNIEnv* env, jobject, jobject) {
  throw_new(env, kIllegalState, nullptr);
}

jobject JNICALL MR_metrics(JNIEnv*, jobject) {
  return nullptr;
}
jboolean JNICALL MR_set_device(JNIEnv*, jobject, jint) {
  return JNI_FALSE;
}
jint JNICALL MR_zero(JNIEnv*, jobject) {
  return 0;
}
void JNICALL MR_device_callback(JNIEnv*, jobject, jboolean) {}
jint JNICALL MR_microphones(JNIEnv*, jobject, jobject) {
  return 0;  // none: the list is left empty
}
jint JNICALL MR_direction(JNIEnv*, jobject, jint) {
  return -1;
}
jint JNICALL MR_zoom(JNIEnv*, jobject, jfloat) {
  return -1;
}

}  // namespace

void register_media_recorder_natives(JNIEnv* env) {
  jclass cls = env->FindClass("android/media/MediaRecorder");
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
  const Method methods[] = {
      {"native_init", "()V", reinterpret_cast<void*>(MR_native_init)},
      {"native_setup",
       "(Ljava/lang/Object;Ljava/lang/String;Landroid/os/Parcel;)V",
       reinterpret_cast<void*>(MR_setup)},
      {"native_finalize", "()V", reinterpret_cast<void*>(MR_release)},
      {"release", "()V", reinterpret_cast<void*>(MR_release)},
      {"native_reset", "()V", reinterpret_cast<void*>(MR_reset)},
      {"setAudioSource", "(I)V", reinterpret_cast<void*>(MR_set_audio_source)},
      {"setVideoSource", "(I)V", reinterpret_cast<void*>(MR_set_video_source)},
      {"setOutputFormat", "(I)V",
       reinterpret_cast<void*>(MR_set_output_format)},
      {"setAudioEncoder", "(I)V",
       reinterpret_cast<void*>(MR_set_audio_encoder)},
      {"setParameter", "(Ljava/lang/String;)V",
       reinterpret_cast<void*>(MR_set_parameter)},
      {"setMaxDuration", "(I)V", reinterpret_cast<void*>(MR_set_max_duration)},
      {"setMaxFileSize", "(J)V", reinterpret_cast<void*>(MR_set_max_size)},
      {"_setOutputFile", "(Ljava/io/FileDescriptor;)V",
       reinterpret_cast<void*>(MR_set_output_file)},
      {"_setNextOutputFile", "(Ljava/io/FileDescriptor;)V",
       reinterpret_cast<void*>(MR_set_next_output_file)},
      {"_prepare", "()V", reinterpret_cast<void*>(MR_prepare)},
      {"start", "()V", reinterpret_cast<void*>(MR_start)},
      {"stop", "()V", reinterpret_cast<void*>(MR_stop)},
      {"pause", "()V", reinterpret_cast<void*>(MR_pause)},
      {"resume", "()V", reinterpret_cast<void*>(MR_resume)},
      {"getMaxAmplitude", "()I", reinterpret_cast<void*>(MR_max_amplitude)},
      {"setPrivacySensitive", "(Z)V", reinterpret_cast<void*>(MR_set_privacy)},
      {"isPrivacySensitive", "()Z", reinterpret_cast<void*>(MR_is_privacy)},
      {"setCamera", "(Landroid/hardware/Camera;)V",
       reinterpret_cast<void*>(MR_no_camera)},
      {"setVideoEncoder", "(I)V", reinterpret_cast<void*>(MR_no_int)},
      {"setVideoFrameRate", "(I)V", reinterpret_cast<void*>(MR_no_int)},
      {"setVideoSize", "(II)V", reinterpret_cast<void*>(MR_no_size)},
      {"getSurface", "()Landroid/view/Surface;",
       reinterpret_cast<void*>(MR_no_surface)},
      {"native_setInputSurface", "(Landroid/view/Surface;)V",
       reinterpret_cast<void*>(MR_no_input_surface)},
      {"native_getMetrics", "()Landroid/os/PersistableBundle;",
       reinterpret_cast<void*>(MR_metrics)},
      {"native_setInputDevice", "(I)Z", reinterpret_cast<void*>(MR_set_device)},
      {"native_getRoutedDeviceId", "()I", reinterpret_cast<void*>(MR_zero)},
      {"native_enableDeviceCallback", "(Z)V",
       reinterpret_cast<void*>(MR_device_callback)},
      {"native_getActiveMicrophones", "(Ljava/util/ArrayList;)I",
       reinterpret_cast<void*>(MR_microphones)},
      {"native_getPortId", "()I", reinterpret_cast<void*>(MR_zero)},
      {"native_setPreferredMicrophoneDirection", "(I)I",
       reinterpret_cast<void*>(MR_direction)},
      {"native_setPreferredMicrophoneFieldDimension", "(F)I",
       reinterpret_cast<void*>(MR_zoom)},
  };
  // NOLINTEND(bugprone-casting-through-void)
  int bound = 0;
  for (const Method& m : methods) {
    const JNINativeMethod nm{const_cast<char*>(m.name),
                             const_cast<char*>(m.sig), m.fn};
    if (env->RegisterNatives(cls, &nm, 1) == JNI_OK) {
      ++bound;
    } else {
      env->ExceptionClear();
      log::w(kTag, "MediaRecorder: could not register {}", m.name);
    }
  }
  log::i(kTag, "android.media.MediaRecorder natives registered ({} of {})",
         bound, std::size(methods));
  env->DeleteLocalRef(cls);
}

}  // namespace acl::runtime
