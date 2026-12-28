// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests; ISO/IEC 14496-12 for where an MP4 file has
// its length. No GPL-3.0 sources.
//
// media::FileRecorder and AudioFileWriter: a tone recorded to a file, what a
// pause leaves out, the limits, and a file that cannot be written.

#include <catch2/catch_test_macros.hpp>

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_record.h"
#include "media/file_recorder.h"

namespace {

using acl::audio::Recorder;
using acl::media::AudioFileConfig;
using acl::media::AudioFileWriter;
using acl::media::FileRecorder;
using File = AudioFileConfig::File;
using std::chrono::milliseconds;

// The silent source's pace, with a tone of half the full scale in it.
class Tone : public acl::audio::Source {
 public:
  bool open(const acl::audio::Format& f, int capacity) override {
    rate_ = f.sample_rate;
    channels_ = f.channels;
    return clock_->open(f, capacity);
  }
  void start() override { clock_->start(); }
  void stop() override { clock_->stop(); }
  void close() override { clock_->close(); }
  int read(std::int16_t* pcm, int frames, bool blocking) override {
    const int n = clock_->read(pcm, frames, blocking);
    for (int i = 0; i < n; ++i, ++at_)
      for (int c = 0; c < channels_; ++c)
        pcm[i * channels_ + c] = static_cast<std::int16_t>(
            16384 * std::sin(2 * 3.14159265 * 440 * at_ / rate_));
    return n;
  }

 private:
  std::unique_ptr<Source> clock_ = acl::audio::make_silent_source();
  int rate_ = 1, channels_ = 1;
  std::int64_t at_ = 0;
};

struct TempFile {
  TempFile() {
    std::string name = "/tmp/a4l-recorder-XXXXXX";
    fd = ::mkstemp(name.data());
    path = name;
  }
  ~TempFile() {
    ::close(fd);
    ::unlink(path.c_str());
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  std::string bytes() const {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  // The sound's length in an MP4 file, from its 'mdhd' box; -1 without one.
  double seconds() const {
    const std::string b = bytes();
    const std::size_t at = b.find("mdhd");
    if (at == std::string::npos || at + 24 > b.size() || b[at + 4] != 0)
      return -1;
    const auto u32 = [&](std::size_t i) {
      std::uint32_t v = 0;
      for (int k = 0; k < 4; ++k)
        v = v << 8 | static_cast<unsigned char>(b[i + std::size_t(k)]);
      return v;
    };
    return double(u32(at + 20)) / u32(at + 16);
  }
  int fd = -1;
  std::string path;
};

struct Made {
  std::unique_ptr<FileRecorder> recorder;
  std::shared_ptr<std::promise<FileRecorder::Event>> event =
      std::make_shared<std::promise<FileRecorder::Event>>();
};

Made make(int fd, FileRecorder::Limits limits = {}, int rate = 24000) {
  AudioFileConfig c;
  c.sample_rate = rate;
  c.bit_rate = 28000;
  std::string why;
  auto writer = AudioFileWriter::create(c, fd, &why);
  if (!writer)
    SKIP("no encoder here: " << why);
  Recorder::Config in;
  in.sample_rate = rate;
  in.channels = 1;
  in.capacity_frames = rate / 2;
  Made m;
  m.recorder = std::make_unique<FileRecorder>(
      std::make_unique<Recorder>(in, std::make_unique<Tone>()),
      std::move(writer), limits,
      [e = m.event](FileRecorder::Event what) { e->set_value(what); });
  return m;
}

}  // namespace

TEST_CASE("a recording is a file that plays", "[media][recorder]") {
  const TempFile f;
  // Longer than the recording: none of it may be left.
  REQUIRE(::ftruncate(f.fd, 1 << 20) == 0);
  Made m = make(f.fd);
  m.recorder->start();
  std::this_thread::sleep_for(milliseconds(500));
  const int peak = m.recorder->max_amplitude();
  CHECK(peak > 16000);
  CHECK(peak < 16500);
  REQUIRE(m.recorder->stop());
  CHECK(m.recorder->stop());  // once more changes nothing
  const std::string b = f.bytes();
  CHECK(b.substr(4, 4) == "ftyp");
  CHECK(b.find("mp4a") != std::string::npos);
  CHECK(b.size() < 20000);
  CHECK(f.seconds() > 0.4);
  CHECK(f.seconds() < 1.0);
}

TEST_CASE("a pause is not in the recording", "[media][recorder]") {
  const TempFile f;
  Made m = make(f.fd);
  m.recorder->start();
  std::this_thread::sleep_for(milliseconds(300));
  m.recorder->pause();
  std::this_thread::sleep_for(milliseconds(1200));
  m.recorder->resume();
  std::this_thread::sleep_for(milliseconds(300));
  REQUIRE(m.recorder->stop());
  CHECK(f.seconds() > 0.45);
  CHECK(f.seconds() < 1.2);
}

TEST_CASE("a recording that is paused can be stopped", "[media][recorder]") {
  const TempFile f;
  Made m = make(f.fd);
  m.recorder->start();
  std::this_thread::sleep_for(milliseconds(200));
  m.recorder->pause();
  CHECK(m.recorder->stop());
}

TEST_CASE("a recording ends at its limit", "[media][recorder]") {
  const TempFile f;
  FileRecorder::Limits limits;
  FileRecorder::Event want = FileRecorder::Event::kMaxDuration;
  SECTION("of time") {
    limits.frames = 24000 / 4;
  }
  SECTION("of size") {
    limits.bytes = 1500;
    want = FileRecorder::Event::kMaxSize;
  }
  Made m = make(f.fd, limits);
  auto ended = m.event->get_future();
  m.recorder->start();
  REQUIRE(ended.wait_for(milliseconds(5000)) == std::future_status::ready);
  CHECK(ended.get() == want);
  if (limits.bytes > 0) {
    CHECK(f.bytes().size() > 1500);
    CHECK(f.bytes().size() < 5000);
  } else {
    CHECK(f.seconds() > 0.2);
    CHECK(f.seconds() < 0.35);
  }
  CHECK(m.recorder->stop());
}

TEST_CASE("a full disk ends the recording", "[media][recorder]") {
  const int full = ::open("/dev/full", O_RDWR | O_CLOEXEC);
  if (full < 0)
    SKIP("no /dev/full");
  AudioFileConfig c;
  c.file = File::kAdts;
  c.sample_rate = 16000;
  std::string why;
  auto w = AudioFileWriter::create(c, full, &why);
  ::close(full);
  if (w) {
    const std::vector<std::int16_t> second(16000, 1000);
    for (int i = 0; i < 30 && w->write(second.data(), 16000); ++i) {
    }
    CHECK_FALSE(w->finish());
  }
}

TEST_CASE("what the encoder does not take is refused", "[media][recorder]") {
  using Codec = AudioFileConfig::Codec;
  CHECK(AudioFileWriter::rate_for(Codec::kAac, 24000) == 24000);
  CHECK(AudioFileWriter::rate_for(Codec::kAac, 10000) == 11025);
  CHECK(AudioFileWriter::rate_for(Codec::kAac, 192000) == 96000);
  CHECK(AudioFileWriter::rate_for(Codec::kOpus, 44100) == 48000);
  const TempFile f;
  AudioFileConfig c;
  c.sample_rate = 10000;
  std::string why;
  CHECK_FALSE(AudioFileWriter::create(c, f.fd, &why));
  CHECK_FALSE(why.empty());
}
