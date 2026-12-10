// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l JNI seam (mirrors svc/sensor/sensor_jni.cpp).
// Delivers acl::svc::location::LocationHub fixes to
// org.acl.internal.AclLocationManager. No GPL-3.0 sources.

#include "svc/location/location_jni.h"

// JNINativeMethod.{name,signature} are char* (not const); the literal method
// table is read-only.
#pragma GCC diagnostic ignored "-Wwrite-strings"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "log/log.h"
#include "svc/location/location.h"

namespace acl::svc::location {
namespace {
constexpr const char* kTag = "acl.svc.location.jni";

JavaVM* g_vm = nullptr;
jclass g_cls = nullptr;               // global ref to AclLocationManager
jmethodID g_on_location = nullptr;    // static onLocationChanged(DDDDDDJZZZ)V
jmethodID g_on_satellites = nullptr;  // static onSatellites([I[I[F[F[F[Z[F)V
jmethodID g_on_nmea = nullptr;        // static onNmea(JLjava/lang/String;)V
// Whether an app has an NMEA listener: sentences cross into Java only then.
std::atomic<bool> g_want_nmea{false};

// android.location.LocationManager.isProviderEnabled backing: does a real
// source exist?
jboolean nAvailable(JNIEnv*, jclass) {
  return LocationHub::instance().available() ? JNI_TRUE : JNI_FALSE;
}

// requestLocationUpdates: begin host updates (idempotent). Returns whether a
// source is delivering.
jboolean nStart(JNIEnv*, jclass) {
  return LocationHub::instance().start() ? JNI_TRUE : JNI_FALSE;
}

void nStop(JNIEnv*, jclass) {
  LocationHub::instance().stop();
}

// registerGnssNmeaCallback / unregisterGnssNmeaCallback: whether any are left.
void nWantNmea(JNIEnv*, jclass, jboolean want) {
  g_want_nmea = want == JNI_TRUE;
  LocationHub::instance().set_nmea_wanted(want == JNI_TRUE);
}

// Hub listener (runs on the source's D-Bus loop thread): push one fix up to
// Java. The loop thread attaches to the JVM as a daemon once (it lives for the
// process), then stays attached.
void deliver(const LocationFix& f) {
  if (g_vm == nullptr || g_cls == nullptr || g_on_location == nullptr)
    return;
  JNIEnv* env = nullptr;
  if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env),
                                          nullptr) != JNI_OK)
      return;
  }
  env->CallStaticVoidMethod(
      g_cls, g_on_location, f.latitude, f.longitude, f.accuracy_m, f.altitude_m,
      f.speed_mps, f.bearing_deg, static_cast<jlong>(f.timestamp_ms),
      f.has_altitude ? JNI_TRUE : JNI_FALSE, f.has_speed ? JNI_TRUE : JNI_FALSE,
      f.has_bearing ? JNI_TRUE : JNI_FALSE);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// Hub satellite listener (the source's thread): the satellites in view, up to
// Java as one array per field.
void deliver_satellites(const std::vector<Satellite>& sats) {
  if (g_vm == nullptr || g_cls == nullptr || g_on_satellites == nullptr)
    return;
  JNIEnv* env = nullptr;
  if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env),
                                          nullptr) != JNI_OK)
      return;
  }
  const auto n = static_cast<jsize>(sats.size());
  std::vector<jint> constellation(sats.size()), svid(sats.size());
  std::vector<jfloat> cn0(sats.size()), el(sats.size()), az(sats.size()),
      carrier(sats.size());
  std::vector<jboolean> used(sats.size());
  for (std::size_t i = 0; i < sats.size(); ++i) {
    constellation[i] = sats[i].constellation;
    svid[i] = sats[i].svid;
    cn0[i] = sats[i].cn0_dbhz;
    el[i] = sats[i].elevation_deg;
    az[i] = sats[i].azimuth_deg;
    used[i] = sats[i].used ? JNI_TRUE : JNI_FALSE;
    carrier[i] = sats[i].carrier_hz;
  }
  jintArray jc = env->NewIntArray(n);
  jintArray js = env->NewIntArray(n);
  jfloatArray jn = env->NewFloatArray(n);
  jfloatArray je = env->NewFloatArray(n);
  jfloatArray ja = env->NewFloatArray(n);
  jbooleanArray ju = env->NewBooleanArray(n);
  jfloatArray jf = env->NewFloatArray(n);
  if (jc != nullptr && js != nullptr && jn != nullptr && je != nullptr &&
      ja != nullptr && ju != nullptr && jf != nullptr) {
    env->SetIntArrayRegion(jc, 0, n, constellation.data());
    env->SetIntArrayRegion(js, 0, n, svid.data());
    env->SetFloatArrayRegion(jn, 0, n, cn0.data());
    env->SetFloatArrayRegion(je, 0, n, el.data());
    env->SetFloatArrayRegion(ja, 0, n, az.data());
    env->SetBooleanArrayRegion(ju, 0, n, used.data());
    env->SetFloatArrayRegion(jf, 0, n, carrier.data());
    env->CallStaticVoidMethod(g_cls, g_on_satellites, jc, js, jn, je, ja, ju,
                              jf);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  for (jobject r : {static_cast<jobject>(jc), static_cast<jobject>(js),
                    static_cast<jobject>(jn), static_cast<jobject>(je),
                    static_cast<jobject>(ja), static_cast<jobject>(ju),
                    static_cast<jobject>(jf)})
    if (r != nullptr)
      env->DeleteLocalRef(r);
}

// Hub NMEA listener (the source's thread): one sentence, with the time it
// came, as AOSP stamps it (System.currentTimeMillis()). The sentence is
// printable ASCII (nmea_from_gpsd_line), so it is valid modified UTF-8.
void deliver_nmea(std::string_view sentence) {
  if (!g_want_nmea || g_vm == nullptr || g_cls == nullptr ||
      g_on_nmea == nullptr)
    return;
  JNIEnv* env = nullptr;
  if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env),
                                          nullptr) != JNI_OK)
      return;
  }
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
  const std::string text(sentence);
  jstring js = env->NewStringUTF(text.c_str());
  if (js != nullptr) {
    env->CallStaticVoidMethod(g_cls, g_on_nmea, static_cast<jlong>(now), js);
    env->DeleteLocalRef(js);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

const JNINativeMethod kMethods[] = {
    {"nAvailable", "()Z", reinterpret_cast<void*>(nAvailable)},
    {"nStart", "()Z", reinterpret_cast<void*>(nStart)},
    {"nStop", "()V", reinterpret_cast<void*>(nStop)},
    {"nWantNmea", "(Z)V", reinterpret_cast<void*>(nWantNmea)},
};
}  // namespace

jint register_location_natives(JNIEnv* env) {
  env->GetJavaVM(&g_vm);
  jclass c = env->FindClass("org/acl/internal/AclLocationManager");
  if (c == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "AclLocationManager not on classpath");
    return JNI_ERR;
  }
  g_cls = static_cast<jclass>(env->NewGlobalRef(c));
  g_on_location =
      env->GetStaticMethodID(g_cls, "onLocationChanged", "(DDDDDDJZZZ)V");
  if (g_on_location == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "AclLocationManager.onLocationChanged missing");
    return JNI_ERR;
  }
  g_on_satellites =
      env->GetStaticMethodID(g_cls, "onSatellites", "([I[I[F[F[F[Z[F)V");
  if (g_on_satellites == nullptr) {
    env->ExceptionClear();  // an older framework: no satellite status
    log::w(kTag, "AclLocationManager.onSatellites missing");
  }
  g_on_nmea = env->GetStaticMethodID(g_cls, "onNmea", "(JLjava/lang/String;)V");
  if (g_on_nmea == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "AclLocationManager.onNmea missing");
  }
  const jint rc = env->RegisterNatives(
      g_cls, kMethods,
      static_cast<jint>(sizeof(kMethods) / sizeof(kMethods[0])));
  env->DeleteLocalRef(c);
  if (rc != JNI_OK) {
    log::w(kTag, "RegisterNatives failed (rc={})", rc);
    return rc;
  }
  LocationHub::instance().set_listener(deliver);
  LocationHub::instance().set_satellite_listener(deliver_satellites);
  LocationHub::instance().set_nmea_listener(deliver_nmea);
  log::i(kTag, "LocationManager natives registered");
  return JNI_OK;
}

}  // namespace acl::svc::location
