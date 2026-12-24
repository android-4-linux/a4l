// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.ModemBridge
// (clean-room) to the svc/modem host backend (ModemManager). No GPL-3.0
// sources.
#include "svc/modem/modem_jni.h"

#include <iterator>
#include <string>
#include <string_view>

#include "log/log.h"
#include "svc/jni_thread.h"
#include "svc/modem/call_keeper.h"
#include "svc/modem/modem_backend.h"

namespace acl::modem {
namespace {

constexpr std::string_view kTag = "svc.modem";

JavaVM* g_vm = nullptr;
jclass g_bridge = nullptr;
jmethodID g_changed = nullptr;
jmethodID g_sms_wanted = nullptr;
jmethodID g_sms = nullptr;
jmethodID g_sms_report = nullptr;

// The state changed: ModemBridge.changed() reads it, on this thread, the
// backend's own.
void on_change(const ModemState&) {
  JNIEnv* env = svc::thread_env(g_vm);
  if (env == nullptr)
    return;
  env->CallStaticVoidMethod(g_bridge, g_changed);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

jbyteArray bytes(JNIEnv* env, const std::string& s);
std::string string_of(JNIEnv* env, jbyteArray a);

void deliver_report(const SmsReport& r) {
  JNIEnv* env = svc::thread_env(g_vm);
  if (env == nullptr || env->PushLocalFrame(4) != JNI_OK)
    return;
  jbyteArray number = bytes(env, r.number);
  jbyteArray time = number != nullptr ? bytes(env, r.time) : nullptr;
  jbyteArray discharge = time != nullptr ? bytes(env, r.discharge) : nullptr;
  if (discharge != nullptr)
    env->CallStaticVoidMethod(g_bridge, g_sms_report, r.id, number, time,
                              discharge, static_cast<jint>(r.reference),
                              static_cast<jint>(r.status));
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->PopLocalFrame(nullptr);
}

// Made when first asked for, and kept as long as the process: the backend's
// thread may be in Java when the process ends.
IModemBackend& backend() {
  static IModemBackend* const b = [] {
    IModemBackend* made = make_modem_backend().release();
    made->set_sink(&on_change);
    made->set_report_sink(&deliver_report);
    return made;
  }();
  return *b;
}

// D-Bus strings are UTF-8, which NewStringUTF takes only in part: an operator's
// name may hold a character outside the BMP. Java decodes the bytes.
jbyteArray bytes(JNIEnv* env, const std::string& s) {
  const auto n = static_cast<jsize>(s.size());
  jbyteArray a = env->NewByteArray(n);
  if (a != nullptr)
    env->SetByteArrayRegion(a, 0, n, reinterpret_cast<const jbyte*>(s.data()));
  return a;
}

// ModemBridge.nState(int[], byte[][]): one snapshot, in the order that
// ModemBridge.State names.
void JNICALL n_state(JNIEnv* env, jclass, jintArray ints, jobjectArray texts) {
  const ModemState s = backend().snapshot();
  const jint n[] = {s.present ? 1 : 0,
                    static_cast<jint>(s.sim),
                    static_cast<jint>(s.service),
                    s.roaming ? 1 : 0,
                    s.network_type,
                    s.signal_percent,
                    static_cast<jint>(s.data),
                    static_cast<jint>(s.call)};
  env->SetIntArrayRegion(ints, 0, static_cast<jsize>(std::size(n)), n);
  const std::string* const t[] = {&s.network_operator, &s.network_operator_name,
                                  &s.sim_operator, &s.sim_operator_name};
  for (jsize i = 0; i < static_cast<jsize>(std::size(t)); ++i) {
    if (env->ExceptionCheck())
      return;
    jbyteArray b = bytes(env, *t[i]);
    if (b == nullptr)
      return;
    env->SetObjectArrayElement(texts, i, b);
    env->DeleteLocalRef(b);
  }
}

// May the app read SMS? Asked for each message, as the user can change it.
bool sms_wanted() {
  JNIEnv* env = svc::thread_env(g_vm);
  if (env == nullptr)
    return false;
  const jboolean yes = env->CallStaticBooleanMethod(g_bridge, g_sms_wanted);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  return yes == JNI_TRUE;
}

void deliver_sms(const Sms& sms) {
  JNIEnv* env = svc::thread_env(g_vm);
  if (env == nullptr || env->PushLocalFrame(4) != JNI_OK)
    return;
  jbyteArray number = bytes(env, sms.number);
  jbyteArray text = number != nullptr ? bytes(env, sms.text) : nullptr;
  jbyteArray time = text != nullptr ? bytes(env, sms.time) : nullptr;
  if (time != nullptr)
    env->CallStaticVoidMethod(g_bridge, g_sms, number, text, time);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->PopLocalFrame(nullptr);
}

// ModemBridge.nRingingNumber(): asks ModemManager.
jbyteArray JNICALL n_ringing_number(JNIEnv* env, jclass) {
  return bytes(env, backend().ringing_number());
}

// ModemBridge.nSimIdentifier(): asks ModemManager.
jbyteArray JNICALL n_sim_identifier(JNIEnv* env, jclass) {
  return bytes(env, backend().sim_identifier());
}

// ModemBridge.nStartCall(number, label), nEndCall(): see call_keeper.h.
jboolean JNICALL n_start_call(JNIEnv* env,
                              jclass,
                              jbyteArray number,
                              jbyteArray label) {
  return start_call(string_of(env, number), string_of(env, label)) ? JNI_TRUE
                                                                   : JNI_FALSE;
}

jboolean JNICALL n_end_call(JNIEnv*, jclass) {
  return end_call() ? JNI_TRUE : JNI_FALSE;
}

// ModemBridge.nStoredSms(limit): number, text and time of each, in turn.
jobjectArray JNICALL n_stored_sms(JNIEnv* env, jclass, jint limit) {
  const std::vector<Sms> held =
      backend().stored_sms(limit > 0 ? static_cast<std::size_t>(limit) : 0);
  jclass bytes_class = env->FindClass("[B");
  if (bytes_class == nullptr)
    return nullptr;
  jobjectArray out = env->NewObjectArray(static_cast<jsize>(held.size() * 3),
                                         bytes_class, nullptr);
  jsize at = 0;
  for (const Sms& sms : held) {
    if (out == nullptr)
      break;
    for (const std::string* part : {&sms.number, &sms.text, &sms.time}) {
      jbyteArray b = bytes(env, *part);
      if (b == nullptr)
        return nullptr;
      env->SetObjectArrayElement(out, at++, b);
      env->DeleteLocalRef(b);
    }
  }
  return out;
}

// ModemBridge.nListenSms(): the app has a receiver for SMS.
void JNICALL n_listen_sms(JNIEnv*, jclass) {
  backend().set_sms_sink({&sms_wanted, &deliver_sms});
}

std::string string_of(JNIEnv* env, jbyteArray a) {
  if (a == nullptr)
    return {};
  std::string s(static_cast<std::size_t>(env->GetArrayLength(a)), '\0');
  env->GetByteArrayRegion(a, 0, static_cast<jsize>(s.size()),
                          reinterpret_cast<jbyte*>(s.data()));
  return s;
}

// ModemBridge.nSendSms(number, text, smsc, reportId): waits for the network.
jint JNICALL n_send_sms(JNIEnv* env,
                        jclass,
                        jbyteArray number,
                        jbyteArray text,
                        jbyteArray smsc,
                        jint report_id) {
  return static_cast<jint>(
      backend().send_sms({string_of(env, number), string_of(env, text),
                          string_of(env, smsc), report_id}));
}

}  // namespace

void register_modem_natives(JNIEnv* env) {
  jclass cls = env->FindClass("org/acl/internal/ModemBridge");
  if (cls == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "org.acl.internal.ModemBridge not on the boot classpath");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nState"), const_cast<char*>("([I[[B)V"),
       reinterpret_cast<void*>(&n_state)},
      {const_cast<char*>("nListenSms"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(&n_listen_sms)},
      {const_cast<char*>("nRingingNumber"), const_cast<char*>("()[B"),
       reinterpret_cast<void*>(&n_ringing_number)},
      {const_cast<char*>("nStartCall"), const_cast<char*>("([B[B)Z"),
       reinterpret_cast<void*>(&n_start_call)},
      {const_cast<char*>("nEndCall"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_end_call)},
      {const_cast<char*>("nSendSms"), const_cast<char*>("([B[B[BI)I"),
       reinterpret_cast<void*>(&n_send_sms)},
      {const_cast<char*>("nStoredSms"), const_cast<char*>("(I)[[B"),
       reinterpret_cast<void*>(&n_stored_sms)},
      {const_cast<char*>("nSimIdentifier"), const_cast<char*>("()[B"),
       reinterpret_cast<void*>(&n_sim_identifier)},
  };
  g_changed = env->GetStaticMethodID(cls, "changed", "()V");
  if (g_changed != nullptr)
    g_sms_wanted = env->GetStaticMethodID(cls, "smsWanted", "()Z");
  if (g_sms_wanted != nullptr)
    g_sms = env->GetStaticMethodID(cls, "sms", "([B[B[B)V");
  if (g_sms != nullptr)
    g_sms_report = env->GetStaticMethodID(cls, "smsReport", "(I[B[B[BII)V");
  if (g_sms_report == nullptr || env->GetJavaVM(&g_vm) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "ModemBridge is not the one this a4l was built with");
  } else {
    g_bridge = static_cast<jclass>(env->NewGlobalRef(cls));
    if (env->RegisterNatives(cls, m, 8) != JNI_OK) {
      env->ExceptionClear();
      log::w(kTag, "RegisterNatives(ModemBridge) failed");
    }
  }
  env->DeleteLocalRef(cls);
}

}  // namespace acl::modem
