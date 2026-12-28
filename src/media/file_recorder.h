// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; Android SDK documentation for
// android.media.MediaRecorder (pause, the duration and size limits, the
// amplitude). No GPL-3.0 sources.
//
// Records an audio::Source to a sound file on a thread of its own.
#ifndef ACL_MEDIA_FILE_RECORDER_H
#define ACL_MEDIA_FILE_RECORDER_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "audio/audio_record.h"
#include "media/audio_file_writer.h"

namespace acl::media {

class FileRecorder {
 public:
  enum class Event { kMaxDuration, kMaxSize, kFailed };
  struct Limits {
    std::int64_t frames = 0;  // 0: none
    std::int64_t bytes = 0;   // 0: none
  };

  // `recorder` is ok(). `on_event` is called on the recording thread, once at
  // most, after the file is finished: the recording has ended by itself.
  FileRecorder(std::unique_ptr<audio::Recorder> recorder,
               std::unique_ptr<AudioFileWriter> writer,
               Limits limits,
               std::function<void(Event)> on_event);
  // Ends the recording as stop() does.
  ~FileRecorder();
  FileRecorder(const FileRecorder&) = delete;
  FileRecorder& operator=(const FileRecorder&) = delete;

  // Not thread-safe, but for max_amplitude().
  void start();
  // What is heard while paused is not recorded, and the device is let go.
  void pause();
  void resume();
  // The file is finished and closed on return. False if it holds nothing or
  // could not be written.
  bool stop();
  // The loudest sample, 0 to 32767, since the last call.
  int max_amplitude() noexcept { return peak_.exchange(0); }

 private:
  void run();

  const std::unique_ptr<audio::Recorder> recorder_;
  const std::unique_ptr<AudioFileWriter> writer_;
  const Limits limits_;
  const std::function<void(Event)> on_event_;
  std::atomic<int> peak_{0};
  std::mutex mu_;
  std::condition_variable cv_;
  bool ending_ = false;  // guarded by mu_
  bool paused_ = false;  // guarded by mu_
  bool good_ = false;    // the thread's, read once it is joined
  std::thread thread_;
};

}  // namespace acl::media

#endif  // ACL_MEDIA_FILE_RECORDER_H
