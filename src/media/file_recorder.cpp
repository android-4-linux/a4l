// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#include "media/file_recorder.h"

#include <pthread.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

namespace acl::media {

FileRecorder::FileRecorder(std::unique_ptr<audio::Recorder> recorder,
                           std::unique_ptr<AudioFileWriter> writer,
                           Limits limits,
                           std::function<void(Event)> on_event)
    : recorder_(std::move(recorder)),
      writer_(std::move(writer)),
      limits_(limits),
      on_event_(std::move(on_event)) {}

FileRecorder::~FileRecorder() {
  stop();
}

void FileRecorder::start() {
  if (thread_.joinable())
    return;
  recorder_->start();
  thread_ = std::thread([this] {
    pthread_setname_np(pthread_self(), "a4l-recorder");
    run();
  });
}

void FileRecorder::pause() {
  {
    const std::lock_guard<std::mutex> lk(mu_);
    paused_ = true;
  }
  recorder_->stop();
}

void FileRecorder::resume() {
  {
    const std::lock_guard<std::mutex> lk(mu_);
    if (!paused_ || ending_)
      return;
  }
  recorder_->start();
  {
    const std::lock_guard<std::mutex> lk(mu_);
    paused_ = false;
  }
  cv_.notify_all();
}

bool FileRecorder::stop() {
  if (!thread_.joinable())
    return good_;
  {
    const std::lock_guard<std::mutex> lk(mu_);
    ending_ = true;
  }
  cv_.notify_all();
  recorder_->stop();  // a read that waits returns with what it has
  thread_.join();
  return good_;
}

void FileRecorder::run() {
  const auto channels = std::size_t(recorder_->config().channels);
  // 20 ms, so that a stop or a limit is noticed soon.
  const int chunk = std::max(recorder_->config().sample_rate / 50, 1);
  std::vector<std::int16_t> pcm(std::size_t(chunk) * channels);
  std::int64_t frames = 0;
  std::optional<Event> event;
  while (!event) {
    int want = chunk;
    if (limits_.frames > 0)
      want = int(std::min<std::int64_t>(want, limits_.frames - frames));
    const int n = recorder_->read(pcm.data(), want, true);
    if (n > 0) {
      int peak = 0;
      for (std::size_t i = 0; i < std::size_t(n) * channels; ++i)
        peak = std::max(peak, std::min(std::abs(int{pcm[i]}), 32767));
      for (int was = peak_.load();
           was < peak && !peak_.compare_exchange_weak(was, peak);) {
      }
      frames += n;
      if (!writer_->write(pcm.data(), n))
        event = Event::kFailed;
      else if (limits_.frames > 0 && frames >= limits_.frames)
        event = Event::kMaxDuration;
      else if (limits_.bytes > 0 && writer_->bytes() >= limits_.bytes)
        event = Event::kMaxSize;
      continue;
    }
    // Stopped, and nothing is left to read.
    std::unique_lock<std::mutex> lk(mu_);
    if (ending_)
      break;
    if (paused_)
      cv_.wait(lk, [this] { return ending_ || !paused_; });
    else  // the source has nothing, though it runs
      cv_.wait_for(lk, std::chrono::milliseconds(20));
  }
  if (event)
    recorder_->stop();
  good_ = writer_->finish() && frames > 0;
  if (event && on_event_)
    on_event_(good_ ? *event : Event::kFailed);
}

}  // namespace acl::media
