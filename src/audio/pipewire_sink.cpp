// SPDX-License-Identifier: Apache-2.0
// Provenance: PipeWire pw_stream API + examples (public, MIT) — pw_thread_loop,
// pw_stream_new_simple, spa_format_audio_raw_build; SPA audio format headers.
// No GPL-3.0 sources.
//
// The PipeWire AudioTrack backend: an OUTPUT pw_stream fed from a FIFO. The
// app's AudioTrack.write() pushes S16 PCM into the FIFO (write()); PipeWire
// pulls it in the realtime on_process callback. Built only when libpipewire is
// present (ACL_HAVE_PIPEWIRE); make_sink() selects it via ACL_AUDIO=pipewire.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string_view>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include "audio/audio.h"
#include "log/log.h"

namespace acl::audio {
namespace {

constexpr std::string_view kTag = "acl.audio";

class PipeWireSink final : public Sink {
 public:
  ~PipeWireSink() override { close(); }

  bool open(const Format& fmt) override {
    fmt_ = fmt;
    frames_ = 0;
    pw_init(nullptr, nullptr);
    inited_ = true;

    loop_ = pw_thread_loop_new("acl-audio", nullptr);
    if (loop_ == nullptr)
      return false;

    static const pw_stream_events events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.process = &PipeWireSink::on_process;
      return e;
    }();

    last_sound_ = Clock::now();
    pw_thread_loop_lock(loop_);
    rest_ = pw_loop_add_event(pw_thread_loop_get_loop(loop_),
                              &PipeWireSink::on_rest, this);
    stream_ = pw_stream_new_simple(
        pw_thread_loop_get_loop(loop_), "acl-audiotrack",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY,
                          "Playback", PW_KEY_MEDIA_ROLE, "Music", nullptr),
        &events, this);
    if (stream_ == nullptr) {
      pw_thread_loop_unlock(loop_);
      return false;
    }

    std::uint8_t pod[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_S16;
    info.rate = static_cast<std::uint32_t>(fmt.sample_rate);
    info.channels = static_cast<std::uint32_t>(fmt.channels);
    const spa_pod* params[1] = {
        spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};

    const int rc = pw_stream_connect(
        stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT |
                                     PW_STREAM_FLAG_MAP_BUFFERS |
                                     PW_STREAM_FLAG_RT_PROCESS),
        params, 1);
    pw_thread_loop_unlock(loop_);
    if (rc < 0)
      return false;

    pw_thread_loop_start(loop_);

    // Wait — bounded — for the stream to actually reach the daemon. Without
    // this a missing/unreachable daemon would leave the stream stuck CONNECTING
    // while we stream PCM into a void (and drain() would then block). If it
    // can't connect within the budget, report failure so the caller falls back
    // to the null sink.
    bool connected = false;
    for (int i = 0; i < 50; ++i) {  // ~500ms budget (10ms steps)
      pw_thread_loop_lock(loop_);
      const pw_stream_state st = pw_stream_get_state(stream_, nullptr);
      pw_thread_loop_unlock(loop_);
      if (st == PW_STREAM_STATE_PAUSED || st == PW_STREAM_STATE_STREAMING) {
        connected = true;
        break;
      }
      if (st == PW_STREAM_STATE_ERROR || st == PW_STREAM_STATE_UNCONNECTED)
        break;
      const timespec ts{0, 10 * 1000 * 1000};  // 10ms
      nanosleep(&ts, nullptr);
    }
    if (!connected) {
      log::w(kTag, "sink=pipewire: no daemon reachable within budget");
      return false;
    }
    log::i(kTag, "sink=pipewire open: {} Hz, {} ch, S16 (streaming to daemon)",
           fmt.sample_rate, fmt.channels);
    return true;
  }

  int write(const std::int16_t* pcm, int n_samples) override {
    if (n_samples <= 0 || stream_ == nullptr)
      return 0;
    bool resting = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      fifo_.insert(fifo_.end(), pcm, pcm + n_samples);
      resting = resting_;
      resting_ = false;
    }
    // on_rest() has the loop's lock from its look at the FIFO to its stop, so
    // this start comes after a stop that did not see these samples.
    if (resting) {
      pw_thread_loop_lock(loop_);
      pw_stream_set_active(stream_, true);
      pw_thread_loop_unlock(loop_);
    }
    frames_ +=
        static_cast<std::uint64_t>(n_samples) /
        static_cast<std::uint64_t>(fmt_.channels > 0 ? fmt_.channels : 1);
    return n_samples;
  }

  void drain() override {
    // Best-effort: let the RT callback consume the FIFO before we tear down.
    // Bounded so a stalled/underrunning stream can never hang the app — the
    // FIFO holds ~1s of audio, so a few seconds is a generous cap.
    if (stream_ == nullptr)
      return;
    for (int i = 0; i < 3; ++i) {  // <= 3s total (1s per wait)
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (fifo_.empty())
          break;
      }
      pw_thread_loop_lock(loop_);
      pw_thread_loop_timed_wait(loop_, 1);  // woken by process; 1s cap per wait
      pw_thread_loop_unlock(loop_);
    }
  }

  void close() override {
    if (closed_)
      return;  // idempotent: nativeRelease closes, then ~PipeWireSink
    closed_ = true;
    if (loop_ != nullptr)
      pw_thread_loop_stop(loop_);
    if (stream_ != nullptr) {
      pw_stream_destroy(stream_);
      stream_ = nullptr;
    }
    if (rest_ != nullptr) {
      pw_loop_destroy_source(pw_thread_loop_get_loop(loop_), rest_);
      rest_ = nullptr;
    }
    if (loop_ != nullptr) {
      pw_thread_loop_destroy(loop_);
      loop_ = nullptr;
    }
    if (inited_) {
      pw_deinit();
      inited_ = false;
    }
    log::i(kTag, "sink=pipewire close: {} frames written", frames_);
  }

  std::uint64_t frames_written() const override { return frames_; }
  std::uint64_t frames_pending() const override {
    std::lock_guard<std::mutex> lk(mu_);
    return fifo_.size() /
           static_cast<std::size_t>(fmt_.channels > 0 ? fmt_.channels : 1);
  }
  std::int64_t latency_ns() const override {
    return latency_ns_.load(std::memory_order_relaxed);
  }

 private:
  using Clock = std::chrono::steady_clock;

  static void on_process(void* data) {
    static_cast<PipeWireSink*>(data)->process();
  }

  // Asked for by process(), which may not stop the stream itself: it runs on
  // the realtime thread. This runs on the loop's, with its lock held.
  static void on_rest(void* data, std::uint64_t /*count*/) {
    auto* self = static_cast<PipeWireSink*>(data);
    {
      const std::lock_guard<std::mutex> lk(self->mu_);
      if (self->resting_ || !self->due_to_rest())
        return;
      self->resting_ = true;
    }
    pw_stream_set_active(self->stream_, false);
  }

  // Under mu_.
  bool due_to_rest() const {
    return fifo_.empty() && Clock::now() - last_sound_ >= kRestAfter;
  }

  // What the graph says lies between this stream and the device: `delay`
  // in ticks of `rate`, and frames the stream's resampler holds. Read in the
  // process callback, where it describes the buffer about to be filled.
  void note_latency() {
    pw_time t{};
    if (pw_stream_get_time_n(stream_, &t, sizeof(t)) < 0 || t.rate.denom == 0)
      return;
    // In floating point: the figures are the graph's, and delay times a
    // billion need not fit 64 bits.
    double ns = 0.0;
    if (t.delay > 0)
      ns = static_cast<double>(t.delay) * 1e9 *
           static_cast<double>(t.rate.num) / static_cast<double>(t.rate.denom);
    if (fmt_.sample_rate > 0)
      ns += static_cast<double>(t.buffered) * 1e9 / fmt_.sample_rate;
    const std::int64_t bounded = ns >= static_cast<double>(kMaxLatencyNs)
                                     ? kMaxLatencyNs
                                     : static_cast<std::int64_t>(ns);
    latency_ns_.store(bounded, std::memory_order_relaxed);
  }

  void process() {
    note_latency();
    pw_buffer* b = pw_stream_dequeue_buffer(stream_);
    if (b == nullptr)
      return;
    spa_buffer* buf = b->buffer;
    auto* dst = static_cast<std::int16_t*>(buf->datas[0].data);
    if (dst == nullptr) {
      pw_stream_queue_buffer(stream_, b);
      return;
    }

    const int ch = fmt_.channels > 0 ? fmt_.channels : 1;
    int max_samples =
        static_cast<int>(buf->datas[0].maxsize / sizeof(std::int16_t));
    if (b->requested != 0) {
      max_samples = std::min(max_samples, static_cast<int>(b->requested) * ch);
    }

    int n = 0;
    bool rest = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      n = std::min(max_samples, static_cast<int>(fifo_.size()));
      for (int i = 0; i < n; ++i)
        dst[i] = fifo_.front(), fifo_.pop_front();
      if (n > 0)
        last_sound_ = Clock::now();
      else
        rest = !resting_ && due_to_rest();
    }
    if (rest && rest_ != nullptr)
      pw_loop_signal_event(pw_thread_loop_get_loop(loop_), rest_);
    for (int i = n; i < max_samples; ++i)
      dst[i] = 0;  // pad underrun with silence
    const int filled = b->requested != 0 ? max_samples : n;

    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride =
        static_cast<std::int32_t>(ch * sizeof(std::int16_t));
    buf->datas[0].chunk->size =
        static_cast<std::uint32_t>(filled) * sizeof(std::int16_t);
    pw_stream_queue_buffer(stream_, b);
  }

  Format fmt_;
  pw_thread_loop* loop_ = nullptr;
  pw_stream* stream_ = nullptr;
  mutable std::mutex mu_;
  std::deque<std::int16_t> fifo_;
  bool resting_ = false;            // stopped, with nothing to play; under mu_
  Clock::time_point last_sound_{};  // when samples last went out; under mu_
  spa_source* rest_ = nullptr;      // runs on_rest() on the loop's thread
  std::uint64_t frames_ = 0;
  // A graph that reports more than this is reporting a fault.
  static constexpr std::int64_t kMaxLatencyNs = 2'000'000'000;
  std::atomic<std::int64_t> latency_ns_{-1};  // -1: not yet read
  bool inited_ = false;
  bool closed_ = false;
};

}  // namespace

std::unique_ptr<Sink> make_pipewire_sink() {
  return std::make_unique<PipeWireSink>();
}

}  // namespace acl::audio
