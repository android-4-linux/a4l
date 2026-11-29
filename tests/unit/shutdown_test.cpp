// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
//
// The list of devices a4l closes itself before the process exits
// (log/shutdown.h). One test case, in order: the list is the process's, and
// once it has begun closing it stays so.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "acl_config.h"
#include "audio/audio.h"
#include "log/shutdown.h"

#if ACL_HAVE_DMABUF_CODEC
#include <memory>

#include "media/dma_codec.h"
#include "src/dma_decoder.h"
#endif

namespace {

std::string g_order;

struct Device {
  char name = '?';
  std::uint64_t token = 0;
  int closed = 0;
  // As a device's own close does: off the list first, then the work.
  void close() {
    acl::shutdown::remove(token);
    ++closed;
    g_order += name;
  }
};

void close_device(void* self) {
  static_cast<Device*>(self)->close();
}

struct Slow {
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  std::atomic<bool> done{false};
  std::uint64_t token = 0;
};

void close_slow(void* self) {
  auto* s = static_cast<Slow*>(self);
  s->entered = true;
  while (!s->release)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  s->done = true;
}

#if ACL_HAVE_DMABUF_CODEC
// A hardware decoder that only counts itself: what is asked is whether its
// device, here the object, is closed.
class CountedDecoder final : public v4l2wc::IDmaDecoder {
 public:
  explicit CountedDecoder(int* alive) : alive_(alive) { ++*alive_; }
  ~CountedDecoder() override { --*alive_; }
  v4l2wc::SubmitResult SubmitBitstream(const std::uint8_t*,
                                       std::size_t,
                                       std::uint64_t) override {
    return v4l2wc::SubmitResult::kOk;
  }
  v4l2wc::DriveResult Drive() override { return v4l2wc::DriveResult::kOk; }
  bool Acquire(v4l2wc::V4l2DmaFrame*) override { return false; }
  void Release(std::uint32_t) override {}
  void Flush() override {}
  void Drain() override {}
  std::uint32_t PoolSize() const override { return 4; }

 private:
  int* alive_;
};
#endif

}  // namespace

TEST_CASE(
    "shutdown: devices are closed once, newest first, and a late one "
    "at once",
    "[shutdown]") {
  namespace sd = acl::shutdown;
  REQUIRE_FALSE(sd::closing());

  // One taken off the list is not closed.
  Device gone{'x'};
  gone.token = sd::add(close_device, &gone);
  REQUIRE(gone.token != 0);
  sd::remove(gone.token);
  sd::remove(gone.token);  // a second time is nothing
  sd::remove(0);

  Device a{'a'}, b{'b'}, c{'c'};
  a.token = sd::add(close_device, &a);
  b.token = sd::add(close_device, &b);
  c.token = sd::add(close_device, &c);
  REQUIRE(a.token != b.token);
  // Closed by its owner before the process ends: not closed again.
  b.close();
  REQUIRE(g_order == "b");

#if ACL_HAVE_ALSA
  // A real device among them: the ALSA sink on alsa-lib's null PCM. It takes
  // samples until the list is closed, and none after.
  ::setenv("ACL_AUDIO", "alsa", 1);
  ::setenv("ACL_ALSA_DEVICE", "null", 1);
  auto sink = acl::audio::make_device_sink();
  acl::audio::Format fmt;
  fmt.sample_rate = 48000;
  fmt.channels = 2;
  REQUIRE(sink->open(fmt));
  const std::vector<std::int16_t> samples(4800, 0);
  CHECK(sink->write(samples.data(), 4800) == 4800);
#endif

#if ACL_HAVE_DMABUF_CODEC
  // And a hardware decoder, as media::DmaCodec holds one.
  int decoders = 0;
  std::string error;
  auto codec = acl::media::DmaCodec::with_factory(
      [&decoders] { return std::make_unique<CountedDecoder>(&decoders); },
      nullptr, 0, &error);
  REQUIRE(codec != nullptr);
  REQUIRE(decoders == 1);
#endif

  // remove() from another thread while the closer runs returns only when the
  // closer has.
  Slow slow;
  slow.token = sd::add(close_slow, &slow);
  std::thread ender([] { sd::close_all(); });
  while (!slow.entered)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(sd::closing());
  std::atomic<bool> removed{false};
  std::thread owner([&] {
    sd::remove(slow.token);
    removed = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK_FALSE(removed.load());
  slow.release = true;
  owner.join();
  CHECK(slow.done.load());
  ender.join();

  // The newest first; each once; a closer may take itself off the list.
  CHECK(g_order == "bca");
  CHECK(gone.closed == 0);
  CHECK(a.closed == 1);
  CHECK(b.closed == 1);
  CHECK(c.closed == 1);

#if ACL_HAVE_ALSA
  // Closed with the rest, by the list and not by its owner.
  CHECK(sink->write(samples.data(), 4800) == 0);
  CHECK(sink->frames_written() == 2400);
  sink->close();  // the owner's own close finds it closed
  // And one opened now is closed before open() returns.
  auto late_sink = acl::audio::make_device_sink();
  REQUIRE(late_sink->open(fmt));
  CHECK(late_sink->write(samples.data(), 4800) == 0);
#endif

#if ACL_HAVE_DMABUF_CODEC
  // Its decoder went with the rest, and is not made again for a packet.
  CHECK(decoders == 0);
  const std::uint8_t unit[4] = {0, 0, 0, 1};
  CHECK(codec->send_packet(unit, sizeof unit, 0, &error) == -1);
  CHECK(decoders == 0);
  codec.reset();  // the owner's own teardown finds nothing to do
  // One made now is closed before with_factory returns.
  auto late_codec = acl::media::DmaCodec::with_factory(
      [&decoders] { return std::make_unique<CountedDecoder>(&decoders); },
      nullptr, 0, &error);
  CHECK(late_codec != nullptr);
  CHECK(decoders == 0);
#endif

  // One opened while the process is closing is closed at once and not listed.
  Device late{'l'};
  late.token = sd::add(close_device, &late);
  CHECK(late.token == 0);
  CHECK(late.closed == 1);
  sd::close_all();  // nothing left: returns
  CHECK(g_order == "bcal");
}
