// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; Android SDK documentation for
// android.media.MediaPlayer (start after the end, looping, the position while
// a seek is under way). No GPL-3.0 sources.
//
// Plays a SoundReader through an audio::Track, on a thread of its own.
#ifndef ACL_MEDIA_SOUND_PLAYER_H
#define ACL_MEDIA_SOUND_PLAYER_H

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "audio/audio_track.h"
#include "media/sound_reader.h"

namespace acl::media {

class SoundPlayer {
 public:
  enum class Event { kCompleted, kSeeked };

  // The sound plays into `sink`. nullptr if that does not open at the sound's
  // rate. `on_event` is called on the player's thread; it may not destroy the
  // player.
  static std::unique_ptr<SoundPlayer> create(
      std::unique_ptr<SoundReader> reader,
      std::unique_ptr<audio::Sink> sink,
      std::function<void(Event)> on_event);
  ~SoundPlayer();
  SoundPlayer(const SoundPlayer&) = delete;
  SoundPlayer& operator=(const SoundPlayer&) = delete;

  // From where it is, or from the beginning once it has completed.
  void start();
  void pause();
  void seek(std::int64_t ms);
  void set_looping(bool on);
  void set_volume(float left, float right) { track_->set_volume(left, right); }

  bool playing() const;
  std::int64_t position_ms() const;
  std::int64_t duration_ms() const noexcept { return duration_ms_; }

 private:
  SoundPlayer(std::unique_ptr<SoundReader> reader,
              std::unique_ptr<audio::Track> track,
              std::function<void(Event)> on_event);
  void run();

  const std::unique_ptr<SoundReader> reader_;  // the thread's
  const std::unique_ptr<audio::Track> track_;
  const std::function<void(Event)> on_event_;
  const std::int64_t duration_ms_;
  mutable std::mutex mu_;  // for all below, and for the track's state
  std::condition_variable cv_;
  bool ending_ = false;
  bool playing_ = false;
  bool completed_ = false;
  bool looping_ = false;
  std::optional<std::int64_t> seek_;
  std::int64_t base_ms_ = 0;  // where the track's position 0 is in the sound
  std::thread thread_;
};

}  // namespace acl::media

#endif  // ACL_MEDIA_SOUND_PLAYER_H
