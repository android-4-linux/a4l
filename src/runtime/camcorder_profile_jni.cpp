// SPDX-License-Identifier: Apache-2.0
// Provenance: original; the native methods declared in AOSP
// frameworks/base/media/java/android/media/CamcorderProfile.java and
// EncoderProfiles.java (Apache-2.0). No GPL-3.0 sources.
#include "runtime/camcorder_profile_jni.h"

#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "log/log.h"
#include "svc/camera/camera.h"
#include "svc/camera/profiles.h"

namespace acl::runtime {
namespace {

constexpr std::string_view kTag = "acl.runtime.camcorder";

// MediaRecorder's and MediaCodecInfo's constants.
constexpr jint kMpeg4 = 2, kH264 = 2, kAac = 3, kAvcBaseline = 1, kAacLc = 2;
constexpr jint kFrameRate = 30, kSeconds = 60;
constexpr jint kAudioBitRate = 96'000, kSampleRate = 48'000, kChannels = 1;

std::optional<svc::camera::Profile> find(jint camera, jint quality) {
  if (camera < 0)
    return std::nullopt;
  // A camera's sizes do not change; asking for them can start the camera
  // stack.
  static std::mutex mutex;
  static std::map<jint, std::string> sizes;
  const std::lock_guard<std::mutex> lock(mutex);
  auto it = sizes.find(camera);
  if (it == sizes.end()) {
    if (static_cast<std::size_t>(camera) >= svc::camera::cameras().size())
      return std::nullopt;
    const auto params =
        svc::camera::unflatten(svc::camera::describe(static_cast<int>(camera)));
    const auto listed = params.find("video-size-values");
    it = sizes
             .emplace(camera,
                      listed != params.end() ? listed->second : std::string())
             .first;
  }
  return svc::camera::profile_for(it->second, quality);
}

void JNICALL native_init(JNIEnv*, jclass) {}

jboolean JNICALL has_profile(JNIEnv*, jclass, jint camera, jint quality) {
  return find(camera, quality) ? JNI_TRUE : JNI_FALSE;
}

jobject JNICALL get_profile(JNIEnv* env,
                            jclass cls,
                            jint camera,
                            jint quality) {
  const auto p = find(camera, quality);
  if (!p) {
    if (jclass ex = env->FindClass("java/lang/RuntimeException"))
      env->ThrowNew(ex, "Error retrieving camcorder profile params");
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "(IIIIIIIIIIII)V");
  if (ctor == nullptr)
    return nullptr;
  return env->NewObject(cls, ctor, kSeconds, quality, kMpeg4, kH264,
                        p->video_bit_rate, kFrameRate, p->width, p->height,
                        kAac, kAudioBitRate, kSampleRate, kChannels);
}

// Null where the camera does not have the quality, as Android answers.
jobject JNICALL
get_profiles(JNIEnv* env, jclass, jint camera, jint quality, jboolean) {
  const auto p = find(camera, quality);
  if (!p)
    return nullptr;
  jclass video = env->FindClass("android/media/EncoderProfiles$VideoProfile");
  jclass audio = env->FindClass("android/media/EncoderProfiles$AudioProfile");
  jclass all = env->FindClass("android/media/EncoderProfiles");
  if (video == nullptr || audio == nullptr || all == nullptr)
    return nullptr;
  jmethodID video_ctor = env->GetMethodID(video, "<init>", "(IIIIII)V");
  jmethodID audio_ctor = env->GetMethodID(audio, "<init>", "(IIIII)V");
  jmethodID all_ctor =
      env->GetMethodID(all, "<init>",
                       "(II[Landroid/media/EncoderProfiles$VideoProfile;"
                       "[Landroid/media/EncoderProfiles$AudioProfile;)V");
  if (video_ctor == nullptr || audio_ctor == nullptr || all_ctor == nullptr)
    return nullptr;
  jobject v = env->NewObject(video, video_ctor, kH264, p->width, p->height,
                             kFrameRate, p->video_bit_rate, kAvcBaseline);
  jobject a = env->NewObject(audio, audio_ctor, kAac, kChannels, kSampleRate,
                             kAudioBitRate, kAacLc);
  if (v == nullptr || a == nullptr)
    return nullptr;
  jobjectArray videos = env->NewObjectArray(1, video, v);
  jobjectArray audios = env->NewObjectArray(1, audio, a);
  if (videos == nullptr || audios == nullptr)
    return nullptr;
  return env->NewObject(all, all_ctor, kSeconds, kMpeg4, videos, audios);
}

}  // namespace

void register_camcorder_profile_natives(JNIEnv* env) {
  jclass cls = env->FindClass("android/media/CamcorderProfile");
  if (cls == nullptr) {
    env->ExceptionClear();
    return;
  }
  const JNINativeMethod methods[] = {
      {const_cast<char*>("native_init"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(native_init)},
      {const_cast<char*>("native_has_camcorder_profile"),
       const_cast<char*>("(II)Z"), reinterpret_cast<void*>(has_profile)},
      {const_cast<char*>("native_get_camcorder_profile"),
       const_cast<char*>("(II)Landroid/media/CamcorderProfile;"),
       reinterpret_cast<void*>(get_profile)},
      {const_cast<char*>("native_get_camcorder_profiles"),
       const_cast<char*>("(IIZ)Landroid/media/EncoderProfiles;"),
       reinterpret_cast<void*>(get_profiles)},
  };
  if (env->RegisterNatives(cls, methods, std::size(methods)) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "android.media.CamcorderProfile: natives not registered");
  }
  env->DeleteLocalRef(cls);
}

}  // namespace acl::runtime
