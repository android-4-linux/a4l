// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
//
// The ALSA sink and source against alsa-lib's "null" PCM, which takes and
// gives samples with no sound card: the calls are the real ones, the device is
// not. ACL_ALSA_DEVICE picks it.
#include <catch2/catch_test_macros.hpp>

#include <alsa/asoundlib.h>
#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include "audio/alsa_device.h"

using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

struct DeviceEnv {
  explicit DeviceEnv(const char* name) { ::setenv("ACL_ALSA_DEVICE", name, 1); }
  ~DeviceEnv() { ::unsetenv("ACL_ALSA_DEVICE"); }
};

std::atomic<int> g_drops{0};
std::atomic<int> g_prepares{0};
std::atomic<int> g_dry{0};  // writes of sound to answer with an underrun

}  // namespace

// In place of alsa-lib's for this program: counted, then passed on.
extern "C" int snd_pcm_drop(snd_pcm_t* pcm) {
  ++g_drops;
  static const auto real =
      reinterpret_cast<int (*)(snd_pcm_t*)>(::dlsym(RTLD_NEXT, "snd_pcm_drop"));
  return real(pcm);
}
extern "C" int snd_pcm_prepare(snd_pcm_t* pcm) {
  ++g_prepares;
  static const auto real = reinterpret_cast<int (*)(snd_pcm_t*)>(
      ::dlsym(RTLD_NEXT, "snd_pcm_prepare"));
  return real(pcm);
}
extern "C" snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t* pcm,
                                            const void* buffer,
                                            snd_pcm_uframes_t size) {
  static const auto real = reinterpret_cast<snd_pcm_sframes_t (*)(
      snd_pcm_t*, const void*, snd_pcm_uframes_t)>(
      ::dlsym(RTLD_NEXT, "snd_pcm_writei"));
  if (g_dry > 0 && *static_cast<const std::int16_t*>(buffer) != 0) {
    --g_dry;
    return -EPIPE;
  }
  return real(pcm, buffer, size);
}

TEST_CASE("alsa: the device is 'default' unless ACL_ALSA_DEVICE names one",
          "[audio][alsa]") {
  ::unsetenv("ACL_ALSA_DEVICE");
  CHECK(acl::audio::alsa_device_name() == "default");
  ::setenv("ACL_ALSA_DEVICE", "", 1);
  CHECK(acl::audio::alsa_device_name() == "default");
  const DeviceEnv env("plughw:7,0");
  CHECK(acl::audio::alsa_device_name() == "plughw:7,0");
}

TEST_CASE("alsa sink: samples written are handed to the device and counted",
          "[audio][alsa]") {
  const DeviceEnv env("null");
  auto sink = acl::audio::make_alsa_sink();
  REQUIRE(sink->open({48000, 2}));
  const std::vector<std::int16_t> pcm(48000 * 2 / 10, 1000);  // 100 ms
  for (int i = 0; i < 5; ++i)
    REQUIRE(sink->write(pcm.data(), static_cast<int>(pcm.size())) ==
            static_cast<int>(pcm.size()));
  CHECK(sink->frames_written() == 5u * 4800u);
  sink->drain();
  CHECK(sink->frames_pending() == 0u);
  CHECK(sink->latency_ns() >= 0);  // read once the device has run
  sink->close();
  sink->close();  // a second close is harmless
  CHECK(sink->frames_written() == 5u * 4800u);
}

// A device left running is powered for as long as the app holds a paused track.
TEST_CASE("alsa sink: a device with nothing to play is stopped",
          "[audio][alsa]") {
  const DeviceEnv env("null");
  auto sink = acl::audio::make_alsa_sink();
  g_drops = 0;
  REQUIRE(sink->open({48000, 2}));
  const std::vector<std::int16_t> pcm(4800 * 2, 1000);  // 100 ms
  const int n = static_cast<int>(pcm.size());
  std::this_thread::sleep_for(milliseconds(200));
  CHECK(g_drops == 1);  // opened: PulseAudio runs a device left prepared
  sink->write(pcm.data(), n);
  std::this_thread::sleep_for(milliseconds(1000));
  CHECK(g_drops == 1);  // a short gap keeps it
  sink->write(pcm.data(), n);
  std::this_thread::sleep_for(milliseconds(3000));
  CHECK(g_drops == 2);
  std::this_thread::sleep_for(milliseconds(2500));
  CHECK(g_drops == 2);  // and not again while it rests
  // The next sound starts it again.
  g_prepares = 0;
  sink->write(pcm.data(), n);
  sink->drain();
  CHECK(g_prepares >= 1);
  CHECK(sink->frames_pending() == 0u);
  CHECK(sink->frames_written() == 3u * 4800u);
  sink->close();
}

namespace {

// What the device was given, by alsa-lib's "file" PCM over "null": runs of
// silence and of sound, in frames.
std::vector<std::pair<bool, int>> runs_of(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<std::pair<bool, int>> runs;
  std::int16_t frame[2];
  while (in.read(reinterpret_cast<char*>(frame), sizeof frame)) {
    const bool sound = frame[0] != 0;
    if (runs.empty() || runs.back().first != sound)
      runs.emplace_back(sound, 0);
    ++runs.back().second;
  }
  return runs;
}

}  // namespace

TEST_CASE("alsa sink: a cushion of silence goes before a sound that starts",
          "[audio][alsa]") {
  char path[] = "/tmp/a4l-alsa-XXXXXX";
  const int fd = ::mkstemp(path);
  REQUIRE(fd >= 0);
  ::close(fd);
  const std::string device = std::string("file:'") + path + "',raw";
  acl::audio::reset_alsa_cushion();
  const DeviceEnv env(device.c_str());
  auto sink = acl::audio::make_alsa_sink();
  REQUIRE(sink->open({48000, 2}));
  const std::vector<std::int16_t> pcm(4800 * 2, 1000);  // 100 ms
  const int n = static_cast<int>(pcm.size());
  // Two that follow each other, then one after the device has run dry.
  sink->write(pcm.data(), n);
  sink->write(pcm.data(), n);
  std::this_thread::sleep_for(milliseconds(600));
  sink->write(pcm.data(), n);
  sink->drain();
  CHECK(sink->frames_written() == 3u * 4800u);  // the app's alone
  sink->close();

  const std::vector<std::pair<bool, int>> runs = runs_of(path);
  ::unlink(path);
  const std::vector<std::pair<bool, int>> want = {
      {false, 2400}, {true, 9600}, {false, 2400}, {true, 4800}};
  CHECK(runs == want);
}

TEST_CASE("alsa sink: running dry in a sound makes the cushion longer",
          "[audio][alsa]") {
  char path[] = "/tmp/a4l-alsa-XXXXXX";
  const int fd = ::mkstemp(path);
  REQUIRE(fd >= 0);
  ::close(fd);
  const std::string device = std::string("file:'") + path + "',raw";
  acl::audio::reset_alsa_cushion();
  const DeviceEnv env(device.c_str());
  auto sink = acl::audio::make_alsa_sink();
  REQUIRE(sink->open({48000, 2}));
  const std::vector<std::int16_t> pcm(4800 * 2, 1000);  // 100 ms
  const int n = static_cast<int>(pcm.size());
  const auto dry = [&](int times) {
    sink->write(pcm.data(), n);
    std::this_thread::sleep_for(milliseconds(20));
    g_dry = times;
    sink->write(pcm.data(), n);
    std::this_thread::sleep_for(milliseconds(700));
  };
  dry(1);
  dry(3);  // up to 200 ms, and no further
  sink->drain();
  sink->close();
  const std::vector<std::pair<bool, int>> runs = runs_of(path);
  ::unlink(path);
  const std::vector<std::pair<bool, int>> want = {
      {false, 2400}, {true, 4800}, {false, 4800},  {true, 4800},
      {false, 4800}, {true, 4800}, {false, 28800}, {true, 4800}};
  CHECK((runs == want));
}

TEST_CASE("alsa sink: a device that cannot be opened fails open()",
          "[audio][alsa]") {
  const DeviceEnv env("a4l-no-such-pcm");
  auto sink = acl::audio::make_alsa_sink();
  CHECK_FALSE(sink->open({48000, 2}));
  std::int16_t one[2] = {0, 0};
  CHECK(sink->write(one, 2) == 0);
  sink->drain();
  sink->close();
}

TEST_CASE("alsa sink: close with samples still queued returns promptly",
          "[audio][alsa]") {
  const DeviceEnv env("null");
  auto sink = acl::audio::make_alsa_sink();
  REQUIRE(sink->open({44100, 1}));
  const std::vector<std::int16_t> pcm(44100, 0);  // a second
  sink->write(pcm.data(), static_cast<int>(pcm.size()));
  const auto t0 = steady_clock::now();
  sink->close();
  CHECK(steady_clock::now() - t0 < milliseconds(1000));
}

TEST_CASE("alsa source: a started source delivers frames from the device",
          "[audio][alsa]") {
  const DeviceEnv env("null");
  auto source = acl::audio::make_alsa_source();
  REQUIRE(source->open({16000, 1}, 1600));
  std::int16_t pcm[160];
  CHECK(source->read(pcm, 160, /*blocking=*/false) == 0);  // not started
  source->start();
  std::fill(pcm, pcm + 160, std::int16_t{7});
  REQUIRE(source->read(pcm, 160, /*blocking=*/true) == 160);
  // The null PCM records silence.
  CHECK(std::all_of(pcm, pcm + 160, [](std::int16_t v) { return v == 0; }));
  const auto t0 = steady_clock::now();
  source->stop();
  CHECK(steady_clock::now() - t0 < milliseconds(1000));
  source->start();  // and again: the device is opened per recording
  REQUIRE(source->read(pcm, 160, /*blocking=*/true) == 160);
  source->close();
}

TEST_CASE("alsa source: with no device a recording is silence, in real time",
          "[audio][alsa]") {
  const DeviceEnv env("a4l-no-such-pcm");
  auto source = acl::audio::make_alsa_source();
  REQUIRE(source->open({16000, 1}, 1600));
  source->start();
  std::this_thread::sleep_for(milliseconds(30));
  std::int16_t pcm[160];
  std::fill(pcm, pcm + 160, std::int16_t{7});
  REQUIRE(source->read(pcm, 160, /*blocking=*/true) == 160);
  CHECK(std::all_of(pcm, pcm + 160, [](std::int16_t v) { return v == 0; }));
  source->close();
}

TEST_CASE("alsa volume: decibels to a linear amplitude and back",
          "[audio][alsa]") {
  using acl::audio::alsa_db_from_linear;
  using acl::audio::alsa_linear_from_db;
  // A control from -102.39 dB to +4.00 dB, as a Raspberry Pi 4's "PCM" is.
  const long lo = -10239, hi = 400;
  CHECK(alsa_linear_from_db(hi, hi) == 1.0f);
  CHECK(alsa_linear_from_db(hi + 100, hi) == 1.0f);
  // 20 dB under the top is a tenth of the amplitude; 6.02 dB is about half.
  CHECK(std::abs(alsa_linear_from_db(hi - 2000, hi) - 0.1f) < 1e-4f);
  CHECK(std::abs(alsa_linear_from_db(hi - 602, hi) - 0.5f) < 1e-3f);
  CHECK(alsa_db_from_linear(1.0f, lo, hi) == hi);
  CHECK(alsa_db_from_linear(2.0f, lo, hi) == hi);
  CHECK(alsa_db_from_linear(0.0f, lo, hi) == lo);
  CHECK(alsa_db_from_linear(-1.0f, lo, hi) == lo);
  CHECK(alsa_db_from_linear(0.1f, lo, hi) == hi - 2000);
  CHECK(alsa_db_from_linear(0.5f, lo, hi) == hi - 602);
  // Quieter than the control goes is its bottom.
  CHECK(alsa_db_from_linear(1e-9f, lo, hi) == lo);
}

TEST_CASE("alsa volume: a device with no mixer reports full volume, fixed",
          "[audio][alsa]") {
  const DeviceEnv env("null");
  auto v = acl::audio::make_alsa_volume();
  REQUIRE(v != nullptr);
  CHECK_FALSE(v->available());
  CHECK(v->volume() == 1.0f);
  CHECK_FALSE(v->muted());
  CHECK_FALSE(v->set_volume(0.5f));
  CHECK_FALSE(v->set_muted(true));
  CHECK(v->volume() == 1.0f);
}
