// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.BluetoothBridge
// (clean-room) to the svc/bluetooth host BlueZ backend (Adapter1/Device1). No
// GPL-3.0 sources.
#include "svc/bluetooth/bt_jni.h"

#include <pthread.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "log/log.h"
#include "svc/bluetooth/bt_backend.h"
#include "svc/jni_thread.h"

namespace acl::bt {
namespace {

constexpr std::string_view kTag = "svc.bluetooth";

// The process-wide Bluetooth backend, created on first native registration and
// kept alive for the VM lifetime (owns the D-Bus connection + async event loop
// + cache).
std::unique_ptr<IBtBackend>& backend() {
  static std::unique_ptr<IBtBackend> b;
  return b;
}

// For the async change sink: the backend fires it on the D-Bus event-loop
// thread; the event thread below (attached to the JVM as a daemon, once) pings
// BluetoothBridge.onBluetoothChanged(), which hops to the app main thread to
// diff + deliver the ACTION_* broadcasts (P2).
JavaVM* g_vm = nullptr;
jclass g_bridge_cls = nullptr;     // global ref
jmethodID g_on_changed = nullptr;  // static void onBluetoothChanged()

// Events reach Java from a thread of their own, never from the D-Bus thread.
// The D-Bus library holds its connection's lock while it runs a callback, and
// every call an app thread makes on that connection takes the same lock. Java
// reached from the callback takes the Bluetooth classes' monitors; an app
// thread holds one of those while it makes a call. Called on the D-Bus thread,
// the two wait on each other for good (seen as a GATT client that stopped
// mid-sequence on a loaded machine). So the D-Bus thread only queues.
class EventThread {
 public:
  // The most advertisements kept waiting. They repeat; requests and replies do
  // not, and are always kept.
  static constexpr std::size_t kMaxWaitingAdverts = 256;

  void post(std::function<void()> fn, bool advert = false) {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      if (advert) {
        if (adverts_ >= kMaxWaitingAdverts)
          return;
        ++adverts_;
      }
      queue_.emplace_back(std::move(fn), advert);
      if (!started_) {
        started_ = true;
        std::thread([this] { run(); }).detach();
      }
    }
    cv_.notify_one();
  }

 private:
  void run() {
    pthread_setname_np(pthread_self(), "a4l-bt-events");
    for (;;) {
      std::function<void()> fn;
      {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] { return !queue_.empty(); });
        fn = std::move(queue_.front().first);
        if (queue_.front().second)
          --adverts_;
        queue_.pop_front();
      }
      fn();
    }
  }

  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::pair<std::function<void()>, bool>> queue_;
  std::size_t adverts_ = 0;
  bool started_ = false;
};

// Never destroyed: its thread runs to the end of the process.
EventThread& events() {
  static auto* const t = new EventThread();
  return *t;
}

void bt_changed() {
  if (g_vm == nullptr || g_bridge_cls == nullptr || g_on_changed == nullptr)
    return;
  JNIEnv* e = svc::thread_env(g_vm);
  if (e == nullptr)
    return;
  e->CallStaticVoidMethod(g_bridge_cls, g_on_changed);
  if (e->ExceptionCheck() == JNI_TRUE)
    e->ExceptionClear();
}

void bt_sink(const AndroidBtState&) {
  events().post(&bt_changed);
}

// Look up one bonded device by address in the current snapshot.
const BtDevice* find_device(const AndroidBtState& s,
                            JNIEnv* env,
                            jstring jaddr) {
  if (jaddr == nullptr)
    return nullptr;
  const char* c = env->GetStringUTFChars(jaddr, nullptr);
  const std::string addr(c != nullptr ? c : "");
  if (c != nullptr)
    env->ReleaseStringUTFChars(jaddr, c);
  for (const BtDevice& d : s.devices)
    if (d.address == addr)
      return &d;
  return nullptr;
}

// Build a String[] of the addresses in `s` selected by `pred(device)`.
template <class Pred>
jobjectArray addresses(JNIEnv* env, const AndroidBtState& s, Pred pred) {
  std::vector<const BtDevice*> sel;
  for (const BtDevice& d : s.devices)
    if (pred(d))
      sel.push_back(&d);
  jclass str_cls = env->FindClass("java/lang/String");
  jobjectArray arr =
      env->NewObjectArray(static_cast<jsize>(sel.size()), str_cls, nullptr);
  if (arr != nullptr)
    for (jsize i = 0; i < static_cast<jsize>(sel.size()); ++i)
      env->SetObjectArrayElement(arr, i,
                                 env->NewStringUTF(sel[i]->address.c_str()));
  env->DeleteLocalRef(str_cls);
  return arr;
}

// BluetoothAdapter.getState() (STATE_OFF when no adapter/backend).
jint JNICALL n_adapter_state(JNIEnv*, jclass) {
  const IBtBackend* b = backend().get();
  return b != nullptr ? b->snapshot().state : kStateOff;
}
jstring JNICALL n_address(JNIEnv* env, jclass) {
  const IBtBackend* b = backend().get();
  return env->NewStringUTF(b != nullptr ? b->snapshot().address.c_str() : "");
}
jstring JNICALL n_name(JNIEnv* env, jclass) {
  const IBtBackend* b = backend().get();
  return env->NewStringUTF(b != nullptr ? b->snapshot().name.c_str() : "");
}
jboolean JNICALL n_is_discovering(JNIEnv*, jclass) {
  const IBtBackend* b = backend().get();
  return (b != nullptr && b->snapshot().discovering) ? JNI_TRUE : JNI_FALSE;
}
// BluetoothAdapter.getBondedDevices() → the paired device addresses.
jobjectArray JNICALL n_bonded_addresses(JNIEnv* env, jclass) {
  IBtBackend* b = backend().get();
  if (b != nullptr)
    b->refresh();
  const AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  return addresses(
      env, s, [](const BtDevice& d) { return d.bond_state == kBondBonded; });
}
// All known device addresses (paired + discovered) — for ACTION_FOUND diffing
// (P2).
jobjectArray JNICALL n_all_devices(JNIEnv* env, jclass) {
  IBtBackend* b = backend().get();
  if (b != nullptr)
    b->refresh();
  const AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  return addresses(env, s, [](const BtDevice&) { return true; });
}
jstring JNICALL n_device_name(JNIEnv* env, jclass, jstring addr) {
  const IBtBackend* b = backend().get();
  const AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  const BtDevice* d = find_device(s, env, addr);
  return env->NewStringUTF(d != nullptr ? d->name.c_str() : "");
}
jint JNICALL n_device_class(JNIEnv* env, jclass, jstring addr) {
  const IBtBackend* b = backend().get();
  const AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  const BtDevice* d = find_device(s, env, addr);
  return d != nullptr ? d->cls : 0;
}
jint JNICALL n_device_bond_state(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  const BtDevice* d = find_device(s, env, addr);
  // A paired device is heard of; another may have been paired unheard.
  if (b != nullptr && (d == nullptr || d->bond_state != kBondBonded)) {
    b->refresh();
    s = b->snapshot();
    d = find_device(s, env, addr);
  }
  return d != nullptr ? d->bond_state : kBondNone;
}
jboolean JNICALL n_device_connected(JNIEnv* env, jclass, jstring addr) {
  const IBtBackend* b = backend().get();
  const AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  const BtDevice* d = find_device(s, env, addr);
  return (d != nullptr && d->connected) ? JNI_TRUE : JNI_FALSE;
}
// BluetoothA2dp.getConnectedDevices(): connected devices advertising an A2DP
// profile.
jobjectArray JNICALL n_a2dp_connected(JNIEnv* env, jclass) {
  const IBtBackend* b = backend().get();
  const AndroidBtState s = b != nullptr ? b->snapshot() : AndroidBtState{};
  return addresses(env, s,
                   [](const BtDevice& d) { return d.connected && d.a2dp; });
}
jboolean JNICALL n_connect_device(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  if (b == nullptr || addr == nullptr)
    return JNI_FALSE;
  const char* c = env->GetStringUTFChars(addr, nullptr);
  const bool ok = c != nullptr && b->connect_device(c);
  if (c != nullptr)
    env->ReleaseStringUTFChars(addr, c);
  return ok ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_disconnect_device(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  if (b == nullptr || addr == nullptr)
    return JNI_FALSE;
  const char* c = env->GetStringUTFChars(addr, nullptr);
  const bool ok = c != nullptr && b->disconnect_device(c);
  if (c != nullptr)
    env->ReleaseStringUTFChars(addr, c);
  return ok ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_set_powered(JNIEnv*, jclass, jboolean on) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->set_powered(on == JNI_TRUE)) ? JNI_TRUE
                                                          : JNI_FALSE;
}
jboolean JNICALL n_turn_on(JNIEnv*, jclass) {
  try {
    IBtBackend* b = backend().get();
    return b != nullptr && b->turn_on() ? JNI_TRUE : JNI_FALSE;
  } catch (...) {
    return JNI_FALSE;
  }
}
jboolean JNICALL n_start_discovery(JNIEnv*, jclass) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->start_discovery()) ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_stop_discovery(JNIEnv*, jclass) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->stop_discovery()) ? JNI_TRUE : JNI_FALSE;
}

// ── LE scan and GATT client ────────────────────────────────────────────────
// The backend reports on its D-Bus event-loop thread. Each report is queued
// to the event thread and handed to a static method of BluetoothBridge there,
// which passes it to the app's callback on a thread of its own.
jmethodID g_on_advert = nullptr, g_on_link = nullptr,
          g_on_connect_failed = nullptr;
jmethodID g_on_read = nullptr, g_on_written = nullptr,
          g_on_changed_value = nullptr;

JNIEnv* event_env() {
  if (g_vm == nullptr || g_bridge_cls == nullptr)
    return nullptr;
  return svc::thread_env(g_vm);
}

void finish_event(JNIEnv* e) {
  if (e->ExceptionCheck() == JNI_TRUE)
    e->ExceptionClear();
}

jbyteArray bytes_of(JNIEnv* e, const std::vector<std::uint8_t>& v) {
  jbyteArray a = e->NewByteArray(static_cast<jsize>(v.size()));
  if (a != nullptr && !v.empty())
    e->SetByteArrayRegion(a, 0, static_cast<jsize>(v.size()),
                          reinterpret_cast<const jbyte*>(v.data()));
  return a;
}

std::string utf(JNIEnv* env, jstring s) {
  if (s == nullptr)
    return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string out(c != nullptr ? c : "");
  if (c != nullptr)
    env->ReleaseStringUTFChars(s, c);
  return out;
}

void le_advert(const LeAdvert& a) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_advert == nullptr)
    return;
  if (e->PushLocalFrame(
          16 + static_cast<jint>(a.uuids.size() + a.manufacturer.size() +
                                 2 * a.service_data.size() + a.other.size())) !=
      0) {
    finish_event(e);
    return;
  }
  jclass str_cls = e->FindClass("java/lang/String");
  jclass bytes_cls = e->FindClass("[B");
  jobjectArray uuids =
      e->NewObjectArray(static_cast<jsize>(a.uuids.size()), str_cls, nullptr);
  for (std::size_t i = 0; i < a.uuids.size(); ++i)
    e->SetObjectArrayElement(uuids, static_cast<jsize>(i),
                             e->NewStringUTF(a.uuids[i].c_str()));
  const auto nm = static_cast<jsize>(a.manufacturer.size());
  jintArray ids = e->NewIntArray(nm);
  jobjectArray mdata = e->NewObjectArray(nm, bytes_cls, nullptr);
  for (jsize i = 0; i < nm; ++i) {
    const jint id = a.manufacturer[static_cast<std::size_t>(i)].first;
    e->SetIntArrayRegion(ids, i, 1, &id);
    e->SetObjectArrayElement(
        mdata, i,
        bytes_of(e, a.manufacturer[static_cast<std::size_t>(i)].second));
  }
  const auto ns = static_cast<jsize>(a.service_data.size());
  jobjectArray suuids = e->NewObjectArray(ns, str_cls, nullptr);
  jobjectArray sdata = e->NewObjectArray(ns, bytes_cls, nullptr);
  for (jsize i = 0; i < ns; ++i) {
    const auto& sd = a.service_data[static_cast<std::size_t>(i)];
    e->SetObjectArrayElement(suuids, i, e->NewStringUTF(sd.first.c_str()));
    e->SetObjectArrayElement(sdata, i, bytes_of(e, sd.second));
  }
  const auto no = static_cast<jsize>(a.other.size());
  jintArray otypes = e->NewIntArray(no);
  jobjectArray odata = e->NewObjectArray(no, bytes_cls, nullptr);
  for (jsize i = 0; i < no; ++i) {
    const jint type = a.other[static_cast<std::size_t>(i)].first;
    e->SetIntArrayRegion(otypes, i, 1, &type);
    e->SetObjectArrayElement(
        odata, i, bytes_of(e, a.other[static_cast<std::size_t>(i)].second));
  }
  e->CallStaticVoidMethod(
      g_bridge_cls, g_on_advert, e->NewStringUTF(a.address.c_str()),
      e->NewStringUTF(a.name.c_str()), static_cast<jint>(a.rssi),
      static_cast<jint>(a.tx_power), a.random_address ? JNI_TRUE : JNI_FALSE,
      uuids, ids, mdata, suuids, sdata, static_cast<jint>(a.flags),
      static_cast<jint>(a.appearance), otypes, odata);
  finish_event(e);
  e->PopLocalFrame(nullptr);
}

void le_link(const std::string& address,
             bool connected,
             bool resolved,
             int reason) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_link == nullptr)
    return;
  jstring a = e->NewStringUTF(address.c_str());
  e->CallStaticVoidMethod(
      g_bridge_cls, g_on_link, a, connected ? JNI_TRUE : JNI_FALSE,
      resolved ? JNI_TRUE : JNI_FALSE, static_cast<jint>(reason));
  finish_event(e);
  e->DeleteLocalRef(a);
}

void le_connect_failed(const std::string& address) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_connect_failed == nullptr)
    return;
  jstring a = e->NewStringUTF(address.c_str());
  e->CallStaticVoidMethod(g_bridge_cls, g_on_connect_failed, a);
  finish_event(e);
  e->DeleteLocalRef(a);
}

void le_read(long request, int status, const std::vector<std::uint8_t>& value) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_read == nullptr)
    return;
  jbyteArray v = bytes_of(e, value);
  e->CallStaticVoidMethod(g_bridge_cls, g_on_read, static_cast<jlong>(request),
                          static_cast<jint>(status), v);
  finish_event(e);
  e->DeleteLocalRef(v);
}

void le_written(long request, int status) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_written == nullptr)
    return;
  e->CallStaticVoidMethod(g_bridge_cls, g_on_written,
                          static_cast<jlong>(request),
                          static_cast<jint>(status));
  finish_event(e);
}

void le_changed(const std::string& path,
                const std::vector<std::uint8_t>& value) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_changed_value == nullptr)
    return;
  jstring p = e->NewStringUTF(path.c_str());
  jbyteArray v = bytes_of(e, value);
  e->CallStaticVoidMethod(g_bridge_cls, g_on_changed_value, p, v);
  finish_event(e);
  e->DeleteLocalRef(p);
  e->DeleteLocalRef(v);
}

jmethodID g_on_pairing = nullptr, g_on_pairing_cancelled = nullptr;
jmethodID g_on_bond_done = nullptr;

void le_pairing(const PairingRequest& r) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_pairing == nullptr)
    return;
  jstring a = e->NewStringUTF(r.address.c_str());
  jstring pin = e->NewStringUTF(r.pin.c_str());
  e->CallStaticVoidMethod(g_bridge_cls, g_on_pairing, static_cast<jlong>(r.id),
                          a, static_cast<jint>(r.kind),
                          static_cast<jint>(r.passkey), pin);
  finish_event(e);
  e->DeleteLocalRef(a);
  e->DeleteLocalRef(pin);
}

void le_pairing_cancelled() {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_pairing_cancelled == nullptr)
    return;
  e->CallStaticVoidMethod(g_bridge_cls, g_on_pairing_cancelled);
  finish_event(e);
}

void le_bond_done(const std::string& address, bool bonded) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_bond_done == nullptr)
    return;
  jstring a = e->NewStringUTF(address.c_str());
  e->CallStaticVoidMethod(g_bridge_cls, g_on_bond_done, a,
                          bonded ? JNI_TRUE : JNI_FALSE);
  finish_event(e);
  e->DeleteLocalRef(a);
}

jboolean JNICALL n_pair(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->pair(utf(env, addr))) ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_cancel_pairing(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->cancel_pairing(utf(env, addr))) ? JNI_TRUE
                                                             : JNI_FALSE;
}
void JNICALL
n_pairing_answer(JNIEnv* env, jclass, jlong id, jboolean accept, jstring text) {
  if (IBtBackend* b = backend().get())
    b->pairing_answer(static_cast<long>(id), accept == JNI_TRUE,
                      utf(env, text));
}

// ── Peripheral role ────────────────────────────────────────────────────────
jmethodID g_on_advertising = nullptr, g_on_server_added = nullptr;
jmethodID g_on_server_request = nullptr, g_on_server_subscribed = nullptr;

void le_advertising(long id, int error) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_advertising == nullptr)
    return;
  e->CallStaticVoidMethod(g_bridge_cls, g_on_advertising,
                          static_cast<jlong>(id), static_cast<jint>(error));
  finish_event(e);
}

void le_server_added(long service, bool ok) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_server_added == nullptr)
    return;
  e->CallStaticVoidMethod(g_bridge_cls, g_on_server_added,
                          static_cast<jlong>(service),
                          ok ? JNI_TRUE : JNI_FALSE);
  finish_event(e);
}

void le_server_request(const ServerRequest& r) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_server_request == nullptr)
    return;
  jstring a = e->NewStringUTF(r.address.c_str());
  jbyteArray v = bytes_of(e, r.value);
  e->CallStaticVoidMethod(
      g_bridge_cls, g_on_server_request, static_cast<jlong>(r.id),
      static_cast<jlong>(r.service), static_cast<jint>(r.index),
      r.write ? JNI_TRUE : JNI_FALSE, a, static_cast<jint>(r.offset),
      static_cast<jint>(r.mtu), v);
  finish_event(e);
  e->DeleteLocalRef(a);
  e->DeleteLocalRef(v);
}

void le_server_subscribed(long service, int index, bool enable) {
  JNIEnv* e = event_env();
  if (e == nullptr || g_on_server_subscribed == nullptr)
    return;
  e->CallStaticVoidMethod(g_bridge_cls, g_on_server_subscribed,
                          static_cast<jlong>(service), static_cast<jint>(index),
                          enable ? JNI_TRUE : JNI_FALSE);
  finish_event(e);
}

std::vector<std::string> strings_of(JNIEnv* env, jobjectArray a) {
  std::vector<std::string> out;
  const jsize n = a != nullptr ? env->GetArrayLength(a) : 0;
  for (jsize i = 0; i < n; ++i) {
    auto s = static_cast<jstring>(env->GetObjectArrayElement(a, i));
    out.push_back(utf(env, s));
    env->DeleteLocalRef(s);
  }
  return out;
}

std::vector<std::uint8_t> bytes_from(JNIEnv* env, jbyteArray a) {
  std::vector<std::uint8_t> v;
  if (a != nullptr) {
    v.resize(static_cast<std::size_t>(env->GetArrayLength(a)));
    if (!v.empty())
      env->GetByteArrayRegion(a, 0, static_cast<jsize>(v.size()),
                              reinterpret_cast<jbyte*>(v.data()));
  }
  return v;
}

std::vector<std::vector<std::uint8_t>> byte_arrays_of(JNIEnv* env,
                                                      jobjectArray a) {
  std::vector<std::vector<std::uint8_t>> out;
  const jsize n = a != nullptr ? env->GetArrayLength(a) : 0;
  for (jsize i = 0; i < n; ++i) {
    auto b = static_cast<jbyteArray>(env->GetObjectArrayElement(a, i));
    out.push_back(bytes_from(env, b));
    env->DeleteLocalRef(b);
  }
  return out;
}

jboolean JNICALL n_advertise_start(JNIEnv* env,
                                   jclass,
                                   jlong id,
                                   jboolean connectable,
                                   jint timeout_s,
                                   jboolean include_name,
                                   jboolean include_tx_power,
                                   jobjectArray uuids,
                                   jobjectArray solicit,
                                   jintArray maker_ids,
                                   jobjectArray maker_data,
                                   jobjectArray service_uuids,
                                   jobjectArray service_data) {
  IBtBackend* b = backend().get();
  if (b == nullptr)
    return JNI_FALSE;
  LeAdvertisement adv;
  adv.connectable = connectable == JNI_TRUE;
  adv.timeout_s = timeout_s;
  adv.include_name = include_name == JNI_TRUE;
  adv.include_tx_power = include_tx_power == JNI_TRUE;
  adv.uuids = strings_of(env, uuids);
  adv.solicit_uuids = strings_of(env, solicit);
  const auto mdata = byte_arrays_of(env, maker_data);
  const jsize nm = maker_ids != nullptr ? env->GetArrayLength(maker_ids) : 0;
  for (jsize i = 0; i < nm && static_cast<std::size_t>(i) < mdata.size(); ++i) {
    jint company = 0;
    env->GetIntArrayRegion(maker_ids, i, 1, &company);
    adv.manufacturer.emplace_back(static_cast<std::uint16_t>(company),
                                  mdata[static_cast<std::size_t>(i)]);
  }
  const auto suuids = strings_of(env, service_uuids);
  const auto sdata = byte_arrays_of(env, service_data);
  for (std::size_t i = 0; i < suuids.size() && i < sdata.size(); ++i)
    adv.service_data.emplace_back(suuids[i], sdata[i]);
  return b->advertise_start(static_cast<long>(id), adv) ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_advertise_stop(JNIEnv*, jclass, jlong id) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->advertise_stop(static_cast<long>(id))) ? JNI_TRUE
                                                                    : JNI_FALSE;
}
// The attributes arrive as parallel arrays, one entry an attribute.
jboolean JNICALL n_server_add(JNIEnv* env,
                              jclass,
                              jlong service,
                              jstring uuid,
                              jboolean primary,
                              jbooleanArray descriptor,
                              jintArray index,
                              jintArray parent,
                              jobjectArray uuids,
                              jintArray properties,
                              jintArray permissions) {
  IBtBackend* b = backend().get();
  if (b == nullptr)
    return JNI_FALSE;
  ServerService svc;
  svc.uuid = utf(env, uuid);
  svc.primary = primary == JNI_TRUE;
  const std::vector<std::string> u = strings_of(env, uuids);
  const auto n = static_cast<jsize>(u.size());
  if (env->GetArrayLength(descriptor) != n || env->GetArrayLength(index) != n ||
      env->GetArrayLength(parent) != n ||
      env->GetArrayLength(properties) != n ||
      env->GetArrayLength(permissions) != n)
    return JNI_FALSE;
  for (jsize i = 0; i < n; ++i) {
    ServerAttribute a;
    jboolean d = JNI_FALSE;
    jint v = 0;
    env->GetBooleanArrayRegion(descriptor, i, 1, &d);
    a.descriptor = d == JNI_TRUE;
    env->GetIntArrayRegion(index, i, 1, &v);
    a.index = v;
    env->GetIntArrayRegion(parent, i, 1, &v);
    a.parent = v;
    a.uuid = u[static_cast<std::size_t>(i)];
    env->GetIntArrayRegion(properties, i, 1, &v);
    a.properties = v;
    env->GetIntArrayRegion(permissions, i, 1, &v);
    a.permissions = v;
    svc.attributes.push_back(std::move(a));
  }
  return b->server_add(static_cast<long>(service), svc) ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_server_remove(JNIEnv*, jclass, jlong service) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->server_remove(static_cast<long>(service)))
             ? JNI_TRUE
             : JNI_FALSE;
}
void JNICALL n_server_respond(JNIEnv* env,
                              jclass,
                              jlong request,
                              jint status,
                              jbyteArray value) {
  if (IBtBackend* b = backend().get())
    b->server_respond(static_cast<long>(request), status,
                      bytes_from(env, value));
}
jboolean JNICALL n_server_notify(JNIEnv* env,
                                 jclass,
                                 jlong service,
                                 jint index,
                                 jbyteArray value) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->server_notify(static_cast<long>(service), index,
                                           bytes_from(env, value)))
             ? JNI_TRUE
             : JNI_FALSE;
}

jboolean JNICALL n_le_scan_start(JNIEnv*, jclass) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->le_scan_start()) ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_le_scan_stop(JNIEnv*, jclass) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->le_scan_stop()) ? JNI_TRUE : JNI_FALSE;
}
jboolean JNICALL n_gatt_connect(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->gatt_connect(utf(env, addr))) ? JNI_TRUE
                                                           : JNI_FALSE;
}
jboolean JNICALL n_gatt_disconnect(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->gatt_disconnect(utf(env, addr))) ? JNI_TRUE
                                                              : JNI_FALSE;
}
// One string an attribute: kind, path, parent, UUID, primary, properties,
// separated by tabs (none of them holds one).
jobjectArray JNICALL n_gatt_attributes(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  const std::vector<GattAttribute> attrs =
      b != nullptr ? b->gatt_attributes(utf(env, addr))
                   : std::vector<GattAttribute>{};
  jclass str_cls = env->FindClass("java/lang/String");
  jobjectArray out =
      env->NewObjectArray(static_cast<jsize>(attrs.size()), str_cls, nullptr);
  for (std::size_t i = 0; out != nullptr && i < attrs.size(); ++i) {
    const GattAttribute& a = attrs[i];
    const std::string line = std::to_string(a.kind) + "\t" + a.path + "\t" +
                             a.parent + "\t" + a.uuid + "\t" +
                             (a.primary ? "1" : "0") + "\t" +
                             std::to_string(a.properties);
    jstring js = env->NewStringUTF(line.c_str());
    env->SetObjectArrayElement(out, static_cast<jsize>(i), js);
    env->DeleteLocalRef(js);
  }
  env->DeleteLocalRef(str_cls);
  return out;
}
jboolean JNICALL n_gatt_read(JNIEnv* env,
                             jclass,
                             jstring path,
                             jboolean descriptor,
                             jlong request) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->gatt_read(utf(env, path), descriptor == JNI_TRUE,
                                       static_cast<long>(request)))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean JNICALL n_gatt_write(JNIEnv* env,
                              jclass,
                              jstring path,
                              jboolean descriptor,
                              jbyteArray value,
                              jint type,
                              jlong request) {
  IBtBackend* b = backend().get();
  if (b == nullptr)
    return JNI_FALSE;
  std::vector<std::uint8_t> v;
  if (value != nullptr) {
    v.resize(static_cast<std::size_t>(env->GetArrayLength(value)));
    if (!v.empty())
      env->GetByteArrayRegion(value, 0, static_cast<jsize>(v.size()),
                              reinterpret_cast<jbyte*>(v.data()));
  }
  return b->gatt_write(utf(env, path), descriptor == JNI_TRUE, v,
                       static_cast<int>(type), static_cast<long>(request))
             ? JNI_TRUE
             : JNI_FALSE;
}
jboolean JNICALL n_gatt_notify(JNIEnv* env,
                               jclass,
                               jstring path,
                               jboolean enable,
                               jlong request) {
  IBtBackend* b = backend().get();
  return (b != nullptr && b->gatt_notify(utf(env, path), enable == JNI_TRUE,
                                         static_cast<long>(request)))
             ? JNI_TRUE
             : JNI_FALSE;
}
jint JNICALL n_gatt_mtu(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return b != nullptr ? b->gatt_mtu(utf(env, addr)) : 0;
}
jobjectArray JNICALL n_device_uuids(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  std::vector<std::string> uuids;
  if (b == nullptr || !b->device_uuids(utf(env, addr), &uuids))
    return nullptr;
  jclass string_class = env->FindClass("java/lang/String");
  if (string_class == nullptr)
    return nullptr;
  jobjectArray a = env->NewObjectArray(static_cast<jsize>(uuids.size()),
                                       string_class, nullptr);
  env->DeleteLocalRef(string_class);
  if (a == nullptr)
    return nullptr;
  for (jsize i = 0; i < static_cast<jsize>(uuids.size()); ++i) {
    jstring s = env->NewStringUTF(uuids[static_cast<std::size_t>(i)].c_str());
    if (s == nullptr)
      return nullptr;
    env->SetObjectArrayElement(a, i, s);
    env->DeleteLocalRef(s);
  }
  return a;
}
jint JNICALL n_device_type(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return b != nullptr ? b->device_type(utf(env, addr)) : 0;
}
jint JNICALL n_device_rssi(JNIEnv* env, jclass, jstring addr) {
  IBtBackend* b = backend().get();
  return b != nullptr ? b->device_rssi(utf(env, addr)) : 127;
}

}  // namespace

void register_bt_natives(JNIEnv* env) {
  if (!backend())
    backend() = make_bt_backend();

  jclass cls = env->FindClass("org/acl/internal/BluetoothBridge");
  if (cls == nullptr) {
    env->ExceptionClear();
    log::w(kTag,
           "org.acl.internal.BluetoothBridge not on the boot classpath; "
           "bluetooth natives not registered");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nAdapterState"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&n_adapter_state)},
      {const_cast<char*>("nAddress"), const_cast<char*>("()Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_address)},
      {const_cast<char*>("nName"), const_cast<char*>("()Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_name)},
      {const_cast<char*>("nIsDiscovering"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_is_discovering)},
      {const_cast<char*>("nBondedAddresses"),
       const_cast<char*>("()[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_bonded_addresses)},
      {const_cast<char*>("nAllDevices"),
       const_cast<char*>("()[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_all_devices)},
      {const_cast<char*>("nDeviceName"),
       const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_device_name)},
      {const_cast<char*>("nDeviceClass"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(&n_device_class)},
      {const_cast<char*>("nDeviceBondState"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(&n_device_bond_state)},
      {const_cast<char*>("nDeviceConnected"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_device_connected)},
      {const_cast<char*>("nA2dpConnected"),
       const_cast<char*>("()[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_a2dp_connected)},
      {const_cast<char*>("nConnectDevice"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_connect_device)},
      {const_cast<char*>("nDisconnectDevice"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_disconnect_device)},
      {const_cast<char*>("nSetPowered"), const_cast<char*>("(Z)Z"),
       reinterpret_cast<void*>(&n_set_powered)},
      {const_cast<char*>("nStartDiscovery"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_start_discovery)},
      {const_cast<char*>("nStopDiscovery"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_stop_discovery)},
      {const_cast<char*>("nPair"), const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_pair)},
      {const_cast<char*>("nCancelPairing"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_cancel_pairing)},
      {const_cast<char*>("nPairingAnswer"),
       const_cast<char*>("(JZLjava/lang/String;)V"),
       reinterpret_cast<void*>(&n_pairing_answer)},
      {const_cast<char*>("nAdvertiseStart"),
       const_cast<char*>("(JZIZZ[Ljava/lang/String;[Ljava/lang/String;[I[[B"
                         "[Ljava/lang/String;[[B)Z"),
       reinterpret_cast<void*>(&n_advertise_start)},
      {const_cast<char*>("nAdvertiseStop"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(&n_advertise_stop)},
      {const_cast<char*>("nServerAdd"),
       const_cast<char*>(
           "(JLjava/lang/String;Z[Z[I[I[Ljava/lang/String;[I[I)Z"),
       reinterpret_cast<void*>(&n_server_add)},
      {const_cast<char*>("nServerRemove"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(&n_server_remove)},
      {const_cast<char*>("nServerRespond"), const_cast<char*>("(JI[B)V"),
       reinterpret_cast<void*>(&n_server_respond)},
      {const_cast<char*>("nServerNotify"), const_cast<char*>("(JI[B)Z"),
       reinterpret_cast<void*>(&n_server_notify)},
      {const_cast<char*>("nLeScanStart"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_le_scan_start)},
      {const_cast<char*>("nLeScanStop"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_le_scan_stop)},
      {const_cast<char*>("nGattConnect"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_gatt_connect)},
      {const_cast<char*>("nGattDisconnect"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_gatt_disconnect)},
      {const_cast<char*>("nGattAttributes"),
       const_cast<char*>("(Ljava/lang/String;)[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_gatt_attributes)},
      {const_cast<char*>("nGattRead"),
       const_cast<char*>("(Ljava/lang/String;ZJ)Z"),
       reinterpret_cast<void*>(&n_gatt_read)},
      {const_cast<char*>("nGattWrite"),
       const_cast<char*>("(Ljava/lang/String;Z[BIJ)Z"),
       reinterpret_cast<void*>(&n_gatt_write)},
      {const_cast<char*>("nGattNotify"),
       const_cast<char*>("(Ljava/lang/String;ZJ)Z"),
       reinterpret_cast<void*>(&n_gatt_notify)},
      {const_cast<char*>("nGattMtu"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(&n_gatt_mtu)},
      {const_cast<char*>("nDeviceRssi"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(&n_device_rssi)},
      {const_cast<char*>("nDeviceUuids"),
       const_cast<char*>("(Ljava/lang/String;)[Ljava/lang/String;"),
       reinterpret_cast<void*>(&n_device_uuids)},
      {const_cast<char*>("nDeviceType"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(&n_device_type)},
  };
  if (env->RegisterNatives(cls, m, sizeof(m) / sizeof(m[0])) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "RegisterNatives(BluetoothBridge) failed");
    env->DeleteLocalRef(cls);
    return;
  }
  log::i(kTag, "bluetooth natives registered (backend: {})", backend()->name());

  // Arm the async change sink → BluetoothBridge.onBluetoothChanged() (P2
  // broadcasts).
  env->GetJavaVM(&g_vm);
  g_bridge_cls = static_cast<jclass>(env->NewGlobalRef(cls));
  g_on_changed = env->GetStaticMethodID(cls, "onBluetoothChanged", "()V");
  if (g_on_changed != nullptr && backend())
    backend()->set_sink(&bt_sink);
  else
    env->ExceptionClear();
  // The LE reports.
  g_on_advert = env->GetStaticMethodID(
      cls, "onLeAdvert",
      "(Ljava/lang/String;Ljava/lang/String;IIZ[Ljava/lang/String;[I[[B"
      "[Ljava/lang/String;[[BII[I[[B)V");
  g_on_link =
      env->GetStaticMethodID(cls, "onGattLink", "(Ljava/lang/String;ZZI)V");
  g_on_connect_failed = env->GetStaticMethodID(cls, "onGattConnectFailed",
                                               "(Ljava/lang/String;)V");
  g_on_read = env->GetStaticMethodID(cls, "onGattRead", "(JI[B)V");
  g_on_written = env->GetStaticMethodID(cls, "onGattWritten", "(JI)V");
  g_on_changed_value =
      env->GetStaticMethodID(cls, "onGattChanged", "(Ljava/lang/String;[B)V");
  g_on_pairing = env->GetStaticMethodID(
      cls, "onPairingRequest", "(JLjava/lang/String;IILjava/lang/String;)V");
  g_on_pairing_cancelled =
      env->GetStaticMethodID(cls, "onPairingCancelled", "()V");
  g_on_bond_done =
      env->GetStaticMethodID(cls, "onBondDone", "(Ljava/lang/String;Z)V");
  g_on_advertising = env->GetStaticMethodID(cls, "onAdvertising", "(JI)V");
  g_on_server_added = env->GetStaticMethodID(cls, "onServerAdded", "(JZ)V");
  g_on_server_request = env->GetStaticMethodID(cls, "onServerRequest",
                                               "(JJIZLjava/lang/String;II[B)V");
  g_on_server_subscribed =
      env->GetStaticMethodID(cls, "onServerSubscribed", "(JIZ)V");
  if (env->ExceptionCheck() == JNI_TRUE) {
    env->ExceptionClear();
    log::w(kTag, "BluetoothBridge lacks the LE callbacks; LE reports dropped");
  } else if (backend()) {
    LeEvents le;
    le.advert = [](const LeAdvert& a) {
      events().post([a] { le_advert(a); }, true);
    };
    le.link = [](const std::string& address, bool connected, bool resolved,
                 int reason) {
      events().post([=] { le_link(address, connected, resolved, reason); });
    };
    le.connect_failed = [](const std::string& address) {
      events().post([=] { le_connect_failed(address); });
    };
    le.read = [](long request, int status,
                 const std::vector<std::uint8_t>& value) {
      events().post([=] { le_read(request, status, value); });
    };
    le.written = [](long request, int status) {
      events().post([=] { le_written(request, status); });
    };
    le.changed = [](const std::string& path,
                    const std::vector<std::uint8_t>& value) {
      events().post([=] { le_changed(path, value); });
    };
    le.pairing = [](const PairingRequest& r) {
      events().post([r] { le_pairing(r); });
    };
    le.pairing_cancelled = [] { events().post(&le_pairing_cancelled); };
    le.bond_done = [](const std::string& address, bool bonded) {
      events().post([=] { le_bond_done(address, bonded); });
    };
    le.advertising = [](long id, int error) {
      events().post([=] { le_advertising(id, error); });
    };
    le.server_added = [](long service, bool ok) {
      events().post([=] { le_server_added(service, ok); });
    };
    le.server_request = [](const ServerRequest& r) {
      events().post([r] { le_server_request(r); });
    };
    le.server_subscribed = [](long service, int index, bool enable) {
      events().post([=] { le_server_subscribed(service, index, enable); });
    };
    backend()->set_le_events(std::move(le));
  }
  env->DeleteLocalRef(cls);

  jclass on = env->FindClass("org/acl/internal/BluetoothSwitch");
  const JNINativeMethod turn_on{const_cast<char*>("nTurnOn"),
                                const_cast<char*>("()Z"),
                                reinterpret_cast<void*>(&n_turn_on)};
  if (on == nullptr || env->RegisterNatives(on, &turn_on, 1) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "RegisterNatives(BluetoothSwitch) failed");
  }
  if (on != nullptr)
    env->DeleteLocalRef(on);
}

}  // namespace acl::bt
