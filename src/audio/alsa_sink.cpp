// SPDX-License-Identifier: Apache-2.0
// Provenance: the ALSA PCM API (alsa-lib, LGPL-2.1, linked dynamically):
// snd_pcm_open, snd_pcm_set_params, snd_pcm_writei, snd_pcm_recover,
// snd_pcm_delay. After pipewire_sink.cpp. No GPL-3.0 sources.
//
// The ALSA AudioTrack backend, for a system with no PipeWire: a playback PCM
// fed from a FIFO by a thread of its own. write() never blocks the app; the
// thread hands the device a period at a time. Built only when alsa-lib is
// present (ACL_HAVE_ALSA); see make_device_sink() for when it is chosen.
//
// The device is "default" unless ACL_ALSA_DEVICE names another. alsa-lib
// converts to the rate and channels asked for where the device differs (its
// "plug" layer, which "default" has).

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <alsa/asoundlib.h>
#include <pthread.h>

#include "audio/alsa_device.h"
#include "audio/audio.h"
#include "log/log.h"
#include "log/shutdown.h"

namespace acl::audio {

std::string alsa_device_name() {
  const char* name = std::getenv("ACL_ALSA_DEVICE");
  return name != nullptr && name[0] != '\0' ? name : "default";
}

namespace {

constexpr std::string_view kTag = "acl.audio";

// What the device is asked to hold: enough that a late thread does not
// underrun it, little enough that a player's picture stays with its sound.
constexpr unsigned kDeviceLatencyUs = 100'000;
// Silence handed over before a sound that starts, and that the device keeps
// queued from then on: an app supplies its samples as they are played, so what
// the device holds at the start is all it ever holds. PulseAudio takes 25 ms at
// a time; with a track's lead of 30 ms alone, each block that came a little
// late was a gap. With that lead it fits in kDeviceLatencyUs. latency_ns()
// counts it.
constexpr int kCushionMs = 50;
// How long the thread waits for the device to take more before it looks at
// whether it has been told to stop.
constexpr int kWaitMs = 200;

class AlsaSink final : public Sink {
 public:
  ~AlsaSink() override { close(); }

  bool open(const Format& fmt) override {
    if (fmt.sample_rate <= 0 || fmt.channels <= 0 || thread_.joinable())
      return false;
    fmt_ = fmt;
    frames_ = 0;
    stop_ = false;
    std::promise<bool> opened;
    std::future<bool> ok = opened.get_future();
    thread_ = std::thread([this, opened = std::move(opened)]() mutable {
      // This thread waits in the driver: no signal may cut that short.
      shutdown::keep_signals_out();
      ::pthread_setname_np(::pthread_self(), "a4l-alsa-out");
      const bool open = open_device();
      opened.set_value(open);
      if (!open)
        return;
      run();
      // What the device still holds is dropped, so the close does not wait
      // for it to play out.
      snd_pcm_drop(pcm_);
      snd_pcm_close(pcm_);
    });
    if (!ok.get()) {
      thread_.join();
      return false;
    }
    closed_ = false;
    log::i(kTag, "sink=alsa open: {} Hz, {} ch, S16, device '{}'",
           fmt.sample_rate, fmt.channels, alsa_device_name());
    // Closed by a4l before the process exits, not by the kernel after.
    stop_token_ = shutdown::add(
        +[](void* self) { static_cast<AlsaSink*>(self)->close(); }, this);
    return true;
  }

  int write(const std::int16_t* pcm, int n_samples) override {
    if (n_samples <= 0 || closed_.load(std::memory_order_acquire))
      return 0;
    {
      const std::lock_guard<std::mutex> lk(mu_);
      fifo_.insert(fifo_.end(), pcm, pcm + n_samples);
    }
    more_.notify_one();
    frames_ += static_cast<std::uint64_t>(n_samples) /
               static_cast<std::uint64_t>(fmt_.channels);
    return n_samples;
  }

  void drain() override {
    // Bounded, as the PipeWire sink's is: a device that has stopped taking
    // samples must not hold the app.
    if (closed_.load(std::memory_order_acquire))
      return;
    std::unique_lock<std::mutex> lk(mu_);
    drain_ = true;
    more_.notify_one();
    drained_.wait_for(lk, std::chrono::seconds(3), [this] { return !drain_; });
    drain_ = false;
  }

  // Called by the owner (nativeRelease, then the destructor) and, when the
  // process is ending, by the thread that ends it: whichever comes first
  // closes, and the other finds it closed. Off the list first, which waits
  // out a close the ending thread has begun, and only then the lock.
  void close() override {
    shutdown::remove(stop_token_.exchange(0));
    const std::lock_guard<std::mutex> once(close_mu_);
    if (closed_.exchange(true))
      return;
    {
      const std::lock_guard<std::mutex> lk(mu_);
      stop_ = true;
      drain_ = false;  // a drain in progress has nothing left to wait for
    }
    more_.notify_one();
    drained_.notify_all();
    if (thread_.joinable())
      thread_.join();
    log::i(kTag, "sink=alsa close: {} frames written", frames_);
  }

  std::uint64_t frames_written() const override { return frames_; }
  std::uint64_t frames_pending() const override {
    const std::lock_guard<std::mutex> lk(mu_);
    return fifo_.size() / static_cast<std::size_t>(fmt_.channels);
  }
  std::int64_t latency_ns() const override {
    return latency_ns_.load(std::memory_order_relaxed);
  }

 private:
  // On the sink's thread, as every call to the device is. An app's native
  // thread opens a sink with another thread's identity for glibc (the donor,
  // src/ndk), and PulseAudio's plugin, which waits for a thread of its own
  // there, then never came back.
  bool open_device() {
    const std::string device = alsa_device_name();
    // Not blocking: a full device answers EAGAIN and the thread waits for room
    // itself, where it can also see that it has been told to stop.
    int rc = snd_pcm_open(&pcm_, device.c_str(), SND_PCM_STREAM_PLAYBACK,
                          SND_PCM_NONBLOCK);
    if (rc < 0) {
      log::w(kTag, "sink=alsa: cannot open '{}' ({})", device,
             snd_strerror(rc));
      pcm_ = nullptr;
      return false;
    }
    rc = snd_pcm_set_params(pcm_, SND_PCM_FORMAT_S16_LE,
                            SND_PCM_ACCESS_RW_INTERLEAVED,
                            static_cast<unsigned>(fmt_.channels),
                            static_cast<unsigned>(fmt_.sample_rate),
                            1 /* let alsa-lib resample */, kDeviceLatencyUs);
    if (rc < 0) {
      log::w(kTag, "sink=alsa: '{}' refused {} Hz, {} ch, S16 ({})", device,
             fmt_.sample_rate, fmt_.channels, snd_strerror(rc));
      snd_pcm_close(pcm_);
      pcm_ = nullptr;
      return false;
    }
    // set_params leaves the device to start once its buffer is full. A sound
    // shorter than the buffer would then never start, so start at the first
    // frame; the FIFO behind it fills faster than the device plays.
    snd_pcm_sw_params_t* sw = nullptr;
    snd_pcm_sw_params_alloca(&sw);
    if (snd_pcm_sw_params_current(pcm_, sw) < 0 ||
        snd_pcm_sw_params_set_start_threshold(pcm_, sw, 1) < 0 ||
        snd_pcm_sw_params(pcm_, sw) < 0) {
      log::w(kTag, "sink=alsa: '{}' would not take a start threshold", device);
      snd_pcm_close(pcm_);
      pcm_ = nullptr;
      return false;
    }
    return true;
  }

  // The frames the device holds and has not yet sounded.
  void note_latency() {
    snd_pcm_sframes_t delay = 0;
    if (snd_pcm_delay(pcm_, &delay) < 0 || delay < 0)
      return;
    const std::int64_t ns =
        static_cast<std::int64_t>(delay) * 1'000'000'000 / fmt_.sample_rate;
    latency_ns_.store(std::min(ns, kMaxLatencyNs), std::memory_order_relaxed);
  }

  // Waits for the device to sound what it holds: until it reports nothing
  // left or stops running (it underruns once it is empty), and no longer than
  // twice what it was asked to hold. Not snd_pcm_drain(), which held a
  // Raspberry Pi 4's bcm2835 device for 3 s after a half-second tone.
  void wait_played() {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::microseconds(2 * kDeviceLatencyUs);
    while (std::chrono::steady_clock::now() < deadline) {
      snd_pcm_sframes_t delay = 0;
      if (snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING ||
          snd_pcm_delay(pcm_, &delay) < 0 || delay <= 0)
        return;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  // Hands `chunk` over, behind a cushion where the device has nothing left to
  // play. Reckoned by the clock, as not every device tells of an underrun; one
  // that does gets it in hand_over(). False when the device is gone for good.
  bool play(const std::vector<std::int16_t>& chunk) {
    using Clock = std::chrono::steady_clock;
    if (Clock::now() >= dry_at_ && !hand_over(silence_))
      return false;
    return hand_over(chunk);
  }

  bool hand_over(const std::vector<std::int16_t>& chunk) {
    const auto ch = static_cast<std::size_t>(fmt_.channels);
    std::size_t done = 0;
    const std::size_t frames = chunk.size() / ch;
    while (done < frames) {
      {
        const std::lock_guard<std::mutex> lk(mu_);
        if (stop_)
          return true;
      }
      const snd_pcm_sframes_t n =
          snd_pcm_writei(pcm_, chunk.data() + done * ch,
                         static_cast<snd_pcm_uframes_t>(frames - done));
      if (n == -EAGAIN) {
        // Full. A device that is full and not running will never make room.
        if (snd_pcm_state(pcm_) == SND_PCM_STATE_PREPARED)
          snd_pcm_start(pcm_);
        snd_pcm_wait(pcm_, kWaitMs);  // an error here shows at the next write
        continue;
      }
      if (n < 0) {
        // An underrun (the FIFO ran dry) or a suspend: start the device again.
        const int rc = snd_pcm_recover(pcm_, static_cast<int>(n), 1);
        if (rc < 0) {
          log::w(kTag, "sink=alsa: device lost ({})", snd_strerror(rc));
          return false;
        }
        // It is empty and has room, and what it does not take is not missed.
        if (n == -EPIPE && &chunk != &silence_) {
          snd_pcm_writei(pcm_, silence_.data(),
                         static_cast<snd_pcm_uframes_t>(silence_.size() / ch));
          dry_at_ = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(kCushionMs);
        }
        continue;
      }
      done += static_cast<std::size_t>(n);
    }
    dry_at_ = std::max(dry_at_, std::chrono::steady_clock::now()) +
              std::chrono::microseconds(static_cast<std::int64_t>(frames) *
                                        1'000'000 / fmt_.sample_rate);
    note_latency();
    return true;
  }

  void run() {
    const auto ch = static_cast<std::size_t>(fmt_.channels);
    // 20 ms at a time: short enough to stop promptly, long enough not to
    // wake for every few samples.
    const std::size_t period =
        std::max<std::size_t>(1,
                              static_cast<std::size_t>(fmt_.sample_rate) / 50) *
        ch;
    std::vector<std::int16_t> chunk;
    silence_.assign(
        static_cast<std::size_t>(fmt_.sample_rate) * kCushionMs / 1000 * ch, 0);
    bool lost = false;
    bool running = false;  // given something to play since it was last stopped
    for (;;) {
      chunk.clear();
      {
        std::unique_lock<std::mutex> lk(mu_);
        const auto due = [this] { return stop_ || drain_ || !fifo_.empty(); };
        if (!running) {
          more_.wait(lk, due);
        } else if (!more_.wait_until(lk, dry_at_ + kRestAfter, due)) {
          lk.unlock();
          snd_pcm_drop(pcm_);
          running = false;
          continue;
        }
        if (stop_)
          return;
        const std::size_t n = std::min(period, fifo_.size());
        chunk.assign(fifo_.begin(),
                     fifo_.begin() + static_cast<std::ptrdiff_t>(n));
        fifo_.erase(fifo_.begin(),
                    fifo_.begin() + static_cast<std::ptrdiff_t>(n));
      }
      // Samples for a device that is gone are dropped, so the FIFO does not
      // grow and the app's writes go on being counted.
      if (!chunk.empty() && !lost) {
        if (!running)
          snd_pcm_prepare(pcm_);  // an error here shows at the write
        lost = !play(chunk);
        running = !lost;
      }
      bool drain = false;
      {
        const std::lock_guard<std::mutex> lk(mu_);
        drain = drain_ && fifo_.empty();
      }
      if (!drain)
        continue;
      if (!lost)
        wait_played();
      const std::lock_guard<std::mutex> lk(mu_);
      drain_ = false;
      drained_.notify_all();
    }
  }

  Format fmt_;
  snd_pcm_t* pcm_ = nullptr;
  std::thread thread_;
  mutable std::mutex mu_;
  std::condition_variable more_;
  std::condition_variable drained_;
  std::deque<std::int16_t> fifo_;
  bool stop_ = false;
  bool drain_ = false;
  std::uint64_t frames_ = 0;
  // When the device has played all it was given. The sink's thread's alone.
  std::chrono::steady_clock::time_point dry_at_{};
  std::vector<std::int16_t> silence_;  // the cushion; that thread's too
  // A device that reports more than this is reporting a fault.
  static constexpr std::int64_t kMaxLatencyNs = 2'000'000'000;
  std::atomic<std::int64_t> latency_ns_{-1};  // -1: not yet read
  std::atomic<bool> closed_{true};
  std::mutex close_mu_;  // one close at a time
  // This sink in the shutdown list. Atomic: the thread that ends the process
  // may close the sink before open() has stored it.
  std::atomic<std::uint64_t> stop_token_{0};
};

}  // namespace

std::unique_ptr<Sink> make_alsa_sink() {
  return std::make_unique<AlsaSink>();
}

}  // namespace acl::audio
