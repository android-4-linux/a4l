// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
//
// media::SoundReader and SoundPlayer on a file AudioFileWriter made, whose
// tone changes from 440 to 880 Hz halfway: what is heard, how long, where a
// seek lands, the end, a loop and a pause.

#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "media/audio_file_writer.h"
#include "media/sound_player.h"

namespace {

using namespace acl::media;
using Clock = std::chrono::steady_clock;
using Event = SoundPlayer::Event;
using std::chrono::milliseconds;

constexpr int kRate = 24000;

// `ms` of a tone at half the full scale: 440 Hz, then 880 Hz.
struct ToneFile {
  explicit ToneFile(int ms, AudioFileConfig::File kind = {}) {
    std::string name = "/tmp/a4l-player-XXXXXX";
    fd = ::mkstemp(name.data());
    ::unlink(name.c_str());
    AudioFileConfig c;
    c.file = kind;
    c.sample_rate = kRate;
    c.bit_rate = 64000;
    std::string why;
    auto w = AudioFileWriter::create(c, fd, &why);
    if (!w)
      SKIP("no encoder here: " << why);
    const int n = kRate / 1000 * ms;
    std::vector<std::int16_t> pcm;
    for (int i = 0; i < n; ++i)
      pcm.push_back(static_cast<std::int16_t>(
          16384 *
          std::sin(2 * 3.14159265 * (i < n / 2 ? 440 : 880) * i / kRate)));
    w->write(pcm.data(), n);
    REQUIRE(w->finish());
  }
  ~ToneFile() { ::close(fd); }
  ToneFile(const ToneFile&) = delete;
  ToneFile& operator=(const ToneFile&) = delete;
  std::unique_ptr<SoundReader> reader() const {
    std::string why;
    auto r = SoundReader::open(file_source(fd, 0, INT64_MAX), &why);
    INFO(why);
    REQUIRE(r);
    return r;
  }
  int fd = -1;
};

// The tone's frequency, by how often it changes sign.
double hertz(const std::vector<std::int16_t>& pcm) {
  int crossings = 0;
  for (std::size_t i = 1; i < pcm.size(); ++i)
    crossings += (pcm[i - 1] < 0) != (pcm[i] < 0);
  return crossings / 2.0 / (double(pcm.size()) / kRate);
}

std::vector<std::int16_t> some(SoundReader& r, std::size_t samples) {
  std::vector<std::int16_t> all, part;
  while (all.size() < samples) {
    r.read(&part);
    if (part.empty())
      break;
    all.insert(all.end(), part.begin(), part.end());
  }
  return all;
}

struct Playing {
  explicit Playing(const ToneFile& f) {
    player = SoundPlayer::create(f.reader(), acl::audio::make_null_sink(),
                                 [this](Event e) {
                                   const std::lock_guard<std::mutex> lk(mu);
                                   ++(e == Event::kCompleted ? ended : sought);
                                   cv.notify_all();
                                 });
    REQUIRE(player);
  }
  bool wait_end(int times, int ms) {
    std::unique_lock<std::mutex> lk(mu);
    return cv.wait_for(lk, milliseconds(ms), [&] { return ended >= times; });
  }
  std::mutex mu;
  std::condition_variable cv;
  int ended = 0, sought = 0;
  std::unique_ptr<SoundPlayer> player;  // last: its thread uses the rest
};

}  // namespace

TEST_CASE("a sound file is read whole", "[media][player]") {
  for (const auto kind :
       {AudioFileConfig::File::kMp4, AudioFileConfig::File::kAdts}) {
    const ToneFile f(1000, kind);
    const auto r = f.reader();
    CHECK(r->sample_rate() == kRate);
    CHECK(r->channels() == 1);
    CHECK(r->duration_ms() > 950);
    CHECK(r->duration_ms() < 1200);
    const auto pcm = some(*r, 1 << 20);
    CHECK(pcm.size() > kRate * 95 / 100);
    CHECK(pcm.size() < kRate * 115 / 100);
    CHECK(std::abs(hertz({pcm.begin() + 4000, pcm.begin() + 9000}) - 440) < 15);
    CHECK(std::abs(hertz({pcm.begin() + 15000, pcm.begin() + 20000}) - 880) <
          15);
  }
}

TEST_CASE("a sound is read at the rate and channels asked for",
          "[media][player]") {
  const ToneFile f(1000);
  std::string why;
  const auto r = SoundReader::open(file_source(f.fd, 0, INT64_MAX), &why,
                                   {.sample_rate = 2 * kRate, .channels = 2});
  INFO(why);
  REQUIRE(r);
  CHECK(r->sample_rate() == 2 * kRate);
  CHECK(r->channels() == 2);
  const auto pcm = some(*r, 1 << 20);
  // Twice the rate, two channels: four times the samples of the file's own.
  CHECK(pcm.size() > 4 * kRate * 95 / 100);
  CHECK(pcm.size() < 4 * kRate * 115 / 100);
  std::vector<std::int16_t> left;
  for (std::size_t i = 16000; i < 36000; i += 4) {
    left.push_back(pcm[i]);
    CHECK(pcm[i] == pcm[i + 1]);
  }
  CHECK(std::abs(hertz(left) - 440) < 15);
}

TEST_CASE("a seek lands where it was asked to", "[media][player]") {
  const ToneFile f(1000);
  const auto r = f.reader();
  REQUIRE(r->seek(600));
  auto pcm = some(*r, 1 << 20);
  // What is left: 400 ms, and the encoder's last step.
  CHECK(pcm.size() > kRate * 37 / 100);
  CHECK(pcm.size() < kRate * 50 / 100);
  CHECK(std::abs(hertz({pcm.begin(), pcm.begin() + 7000}) - 880) < 15);
  REQUIRE(r->seek(0));  // from the end, back
  pcm = some(*r, 6000);
  CHECK(std::abs(hertz({pcm.begin() + 1000, pcm.begin() + 6000}) - 440) < 15);
}

TEST_CASE("not a sound file", "[media][player]") {
  std::string name = "/tmp/a4l-player-XXXXXX", why;
  const int fd = ::mkstemp(name.data());
  ::unlink(name.c_str());
  REQUIRE(::write(fd, "no sound in this", 16) == 16);
  CHECK_FALSE(SoundReader::open(file_source(fd, 0, 16), &why));
  CHECK_FALSE(why.empty());
  CHECK_FALSE(SoundReader::open(file_source(-1, 0, 16), &why));
  ::close(fd);
}

TEST_CASE("a sound plays to its end, and again", "[media][player]") {
  const ToneFile f(500);
  Playing p(f);
  CHECK_FALSE(p.player->playing());
  CHECK(p.player->position_ms() == 0);
  const auto t0 = Clock::now();
  p.player->start();
  CHECK(p.player->playing());
  std::this_thread::sleep_for(milliseconds(250));
  CHECK(p.player->position_ms() > 50);
  CHECK(p.player->position_ms() < 400);
  REQUIRE(p.wait_end(1, 5000));
  CHECK(Clock::now() - t0 > milliseconds(450));
  CHECK_FALSE(p.player->playing());
  CHECK(p.player->position_ms() == p.player->duration_ms());
  p.player->start();
  CHECK(p.player->position_ms() < 100);
  CHECK(p.wait_end(2, 5000));
}

TEST_CASE("a pause holds the place", "[media][player]") {
  const ToneFile f(700);
  Playing p(f);
  p.player->start();
  std::this_thread::sleep_for(milliseconds(300));
  p.player->pause();
  const auto at = p.player->position_ms();
  std::this_thread::sleep_for(milliseconds(1000));
  CHECK(p.player->position_ms() == at);
  CHECK_FALSE(p.wait_end(1, 0));
  p.player->start();
  CHECK(p.wait_end(1, 5000));
}

TEST_CASE("a seek while it plays, and while it does not", "[media][player]") {
  const ToneFile f(2000);
  Playing p(f);
  p.player->seek(1500);
  CHECK(p.player->position_ms() == 1500);
  CHECK_FALSE(p.player->playing());
  const auto t0 = Clock::now();
  p.player->start();
  p.player->seek(1700);
  CHECK(p.wait_end(1, 5000));
  CHECK(Clock::now() - t0 < milliseconds(1500));
  p.player->seek(99999);  // beyond the end
  CHECK(p.player->position_ms() == p.player->duration_ms());
}

TEST_CASE("a loop does not end", "[media][player]") {
  const ToneFile f(200);
  Playing p(f);
  p.player->set_looping(true);
  p.player->start();
  CHECK_FALSE(p.wait_end(1, 1000));
  CHECK(p.player->playing());
  CHECK(p.player->position_ms() <= p.player->duration_ms());
  p.player->set_looping(false);
  CHECK(p.wait_end(1, 5000));
}
