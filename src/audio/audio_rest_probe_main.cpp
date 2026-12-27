// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l dev tool; after capture_probe_main.cpp. No GPL-3.0 sources.
//
// acl-audio-rest-probe: a 0.5 s tone, 5 s with nothing to play, and the tone
// again, through one open sink. A line before each part, so that a test can
// look at the sound server meanwhile (run_audio_rest_test.py).
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include "audio/audio.h"

int main() {
  constexpr int kRate = 48000;
  auto sink = acl::audio::make_device_sink();
  if (sink == nullptr || !sink->open({kRate, 2})) {
    std::fprintf(stderr, "no device\n");
    return 1;
  }
  // 480 Hz, a square wave: a period is 100 frames.
  std::vector<std::int16_t> tone(static_cast<std::size_t>(kRate / 2 * 2));
  for (std::size_t i = 0; i < tone.size(); ++i)
    tone[i] = (i / 2 / 50) % 2 == 0 ? 8000 : -8000;
  const auto part = [&](const char* name, int ms) {
    std::printf("%s\n", name);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  };
  sink->write(tone.data(), static_cast<int>(tone.size()));
  part("playing", 500);
  part("quiet", 5000);
  sink->write(tone.data(), static_cast<int>(tone.size()));
  part("again", 1500);
  std::printf("pending %llu\n",
              static_cast<unsigned long long>(sink->frames_pending()));
  sink->close();
  return 0;
}
