// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#include "media/sound_player.h"

#include <pthread.h>

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace acl::media {

std::unique_ptr<SoundPlayer> SoundPlayer::create(
    std::unique_ptr<SoundReader> reader,
    std::unique_ptr<audio::Sink> sink,
    std::function<void(Event)> on_event) {
  audio::Track::Config c;
  c.sample_rate = reader->sample_rate();
  c.channels = reader->channels();
  // A fifth of a second ahead: reading a file may be slow for a moment.
  c.capacity_frames = std::max(
      c.sample_rate / 5, audio::Track::min_capacity_frames(c.sample_rate));
  if (!audio::Track::valid(c))
    return nullptr;
  auto track = std::make_unique<audio::Track>(c, std::move(sink));
  if (!track->ok())
    return nullptr;
  return std::unique_ptr<SoundPlayer>(new SoundPlayer(
      std::move(reader), std::move(track), std::move(on_event)));
}

SoundPlayer::SoundPlayer(std::unique_ptr<SoundReader> reader,
                         std::unique_ptr<audio::Track> track,
                         std::function<void(Event)> on_event)
    : reader_(std::move(reader)),
      track_(std::move(track)),
      on_event_(std::move(on_event)),
      duration_ms_(reader_->duration_ms()) {
  thread_ = std::thread([this] {
    pthread_setname_np(pthread_self(), "a4l-player");
    run();
  });
}

SoundPlayer::~SoundPlayer() {
  {
    const std::lock_guard<std::mutex> lk(mu_);
    ending_ = true;
  }
  cv_.notify_all();
  track_->shutdown();  // lets a write go
  thread_.join();
}

void SoundPlayer::start() {
  {
    const std::lock_guard<std::mutex> lk(mu_);
    if (playing_)
      return;
    playing_ = true;
    if (std::exchange(completed_, false) && !seek_)
      seek_ = 0;
    if (!seek_)
      track_->play();  // after a seek the thread does it
  }
  cv_.notify_all();
}

void SoundPlayer::pause() {
  const std::lock_guard<std::mutex> lk(mu_);
  playing_ = false;
  track_->pause();
}

void SoundPlayer::seek(std::int64_t ms) {
  {
    const std::lock_guard<std::mutex> lk(mu_);
    ms = std::max<std::int64_t>(ms, 0);
    if (duration_ms_ >= 0)
      ms = std::min(ms, duration_ms_);
    seek_ = ms;
    completed_ = false;
    track_->pause();  // a write that waits returns
  }
  cv_.notify_all();
}

void SoundPlayer::set_looping(bool on) {
  const std::lock_guard<std::mutex> lk(mu_);
  looping_ = on;
}

bool SoundPlayer::playing() const {
  const std::lock_guard<std::mutex> lk(mu_);
  return playing_;
}

std::int64_t SoundPlayer::position_ms() const {
  const std::lock_guard<std::mutex> lk(mu_);
  if (seek_)
    return *seek_;
  if (completed_ && duration_ms_ >= 0)
    return duration_ms_;
  std::int64_t ms = base_ms_ + static_cast<std::int64_t>(track_->position()) *
                                   1000 / track_->config().sample_rate;
  if (duration_ms_ > 0)
    // Past the end while looping: the track plays one time after the other.
    ms = looping_ ? ms % duration_ms_ : std::min(ms, duration_ms_);
  return ms;
}

void SoundPlayer::run() {
  using std::chrono::milliseconds;
  const auto channels = std::size_t(track_->config().channels);
  std::vector<std::int16_t> pcm;
  std::size_t used = 0;     // samples of `pcm` the track has
  std::uint64_t given = 0;  // frames, since the track's position was 0
  bool ended = false;       // the reader has no more
  bool any = false;         // it had some since its last seek
  std::unique_lock<std::mutex> lk(mu_);
  for (;;) {
    cv_.wait(lk, [this] { return ending_ || seek_ || playing_; });
    if (ending_)
      return;
    if (seek_) {
      const std::int64_t to = *seek_;
      lk.unlock();
      reader_->seek(to);
      pcm.clear();
      used = 0;
      ended = any = false;
      lk.lock();
      track_->pause();
      track_->flush();
      given = 0;
      base_ms_ = to;
      if (seek_ != to)
        continue;  // elsewhere meanwhile
      seek_.reset();
      if (playing_)
        track_->play();
      lk.unlock();
      on_event_(Event::kSeeked);
      lk.lock();
      continue;
    }
    if (used < pcm.size()) {
      lk.unlock();
      const int n = track_->write(pcm.data() + used,
                                  int((pcm.size() - used) / channels), true);
      lk.lock();
      if (n > 0) {
        used += std::size_t(n) * channels;
        given += std::uint64_t(n);
      }
      continue;
    }
    if (!ended) {
      lk.unlock();
      reader_->read(&pcm);
      used = 0;
      ended = pcm.empty();
      any = any || !ended;
      lk.lock();
      // Once more, unless there is nothing in it to play.
      if (ended && looping_ && any && !seek_) {
        lk.unlock();
        ended = !reader_->seek(0);
        any = false;
        lk.lock();
      }
      continue;
    }
    // The rest plays out. A pause or a seek meanwhile is seen above.
    if (track_->position() < given) {
      cv_.wait_for(lk, milliseconds(10));
      continue;
    }
    playing_ = false;
    completed_ = true;
    track_->pause();
    track_->flush();
    given = 0;
    lk.unlock();
    on_event_(Event::kCompleted);
    lk.lock();
  }
}

}  // namespace acl::media
