// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; gpsd's JSON stream as gpsd_json(5) documents
// it, as `gpspipe -w` records it; the replay source of toyota-connected/
// ivi-homescreen's location service (shared/src/location/file_source,
// Apache-2.0), re-implemented. No GPL-3.0 sources.
#include "svc/location/replay_source.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

#include "log/log.h"
#include "svc/location/gpsd_tpv.h"

namespace acl::svc::location {
namespace {
constexpr const char* kTag = "acl.svc.location";
// As the gpsd source's: a longer line is not gpsd's.
constexpr std::size_t kMaxLine = 64 * 1024;
constexpr std::int64_t kDefaultGapMs = 1000;
constexpr std::int64_t kMaxGapMs = 60000;
// Fast is not a busy loop: a looping capture would hold a core.
constexpr int kFastStepMs = 1;
constexpr std::int64_t kNone = std::numeric_limits<std::int64_t>::min();

std::int64_t monotonic_ms() {
  struct timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

std::int64_t realtime_ms() {
  struct timespec ts{};
  ::clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// The one thread that replays, for the life of the process once a replay
// source has started, as the gpsd source's: it delivers into the Java runtime,
// which a thread that has done so must not exit under, and the hub that stops
// a source holds a lock the delivery takes, so stopping never waits for it.
class ReplayWorker {
 public:
  static ReplayWorker& instance() {
    static ReplayWorker* worker = new ReplayWorker;  // never destroyed
    return *worker;
  }

  void activate(std::string path,
                ReplayOptions options,
                LocationSink sink,
                SatelliteSink satellites,
                NmeaSink nmea) {
    {
      const std::lock_guard<std::mutex> lock(m_);
      path_ = std::move(path);
      options_ = options;
      sink_ = std::move(sink);
      satellites_ = std::move(satellites);
      nmea_ = std::move(nmea);
      active_ = true;
      ++generation_;
      if (wake_fd_ < 0)
        wake_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
      if (!thread_started_) {
        thread_started_ = true;
        std::thread([this] { run(); }).detach();
      }
    }
    wake();
  }

  void deactivate() {
    {
      const std::lock_guard<std::mutex> lock(m_);
      active_ = false;
      sink_ = nullptr;
      satellites_ = nullptr;
      nmea_ = nullptr;
      ++generation_;
    }
    wake();
  }

 private:
  struct Job {
    std::uint64_t generation = 0;
    bool active = false;
    std::string path;
    ReplayOptions options;
    LocationSink sink;
    SatelliteSink satellites;
    NmeaSink nmea;
  };

  Job job() {
    const std::lock_guard<std::mutex> lock(m_);
    return Job{generation_, active_,     path_, options_,
               sink_,       satellites_, nmea_};
  }
  bool current(const Job& j) {
    const std::lock_guard<std::mutex> lock(m_);
    return j.generation == generation_;
  }
  void wake() const {
    const std::uint64_t one = 1;
    if (wake_fd_ >= 0)
      (void)!::write(wake_fd_, &one, sizeof(one));
  }
  // Waits for the job to change, for at most `ms` (forever if negative).
  void wait(int ms) const {
    struct pollfd p{wake_fd_, POLLIN, 0};
    if (::poll(&p, 1, ms) > 0) {
      std::uint64_t n = 0;
      (void)!::read(wake_fd_, &n, sizeof(n));
    }
  }
  // Waits `ms`, all of it unless the job changes; false if it did. A wakeup
  // that does not change the job (the one the job's start sent is still
  // there when the first wait begins) does not cut the wait short.
  bool pause(const Job& j, std::int64_t ms) {
    const std::int64_t until = monotonic_ms() + ms;
    for (std::int64_t left = ms; left > 0; left = until - monotonic_ms()) {
      wait(static_cast<int>(left));
      if (!current(j))
        return false;
    }
    return current(j);
  }
  // Plays the capture until it ends, or the job changes.
  void play(const Job& j) {
    std::FILE* f = std::fopen(j.path.c_str(), "re");
    if (f == nullptr) {
      log::w(kTag, "replay: cannot open {} ({})", j.path, std::strerror(errno));
      return;
    }
    const std::int64_t start = realtime_ms();
    std::int64_t offset = 0;  // the length of the passes before this one
    std::string line(kMaxLine + 2, '\0');
    bool told_long = false;
    SkyReports sky;
    for (int pass = 0;; ++pass) {
      std::int64_t first = kNone, previous = kNone;
      int delivered = 0;
      while (std::fgets(line.data(), static_cast<int>(line.size()), f) !=
             nullptr) {
        std::size_t len = std::strlen(line.data());
        if (len > 0 && line[len - 1] != '\n' && !std::feof(f)) {
          // Longer than any gpsd line: skip it.
          for (int c = std::fgetc(f); c != EOF && c != '\n';
               c = std::fgetc(f)) {
          }
          if (!told_long) {
            told_long = true;
            log::w(kTag, "replay: a line of over {} bytes skipped", kMaxLine);
          }
          continue;
        }
        const std::string_view text(line.data(), len);
        // The satellites in view and NMEA sentences go out as they are read;
        // the fixes either side of them set the pace.
        std::string_view sentence;
        if (j.nmea && nmea_from_gpsd_line(text, &sentence)) {
          if (current(j))
            j.nmea(sentence);
          continue;
        }
        std::vector<Satellite> sats;
        bool banded = false;
        if (j.satellites && satellites_from_gpsd_line(text, &sats, &banded)) {
          if (sky.keep(banded, &sats) && current(j))
            j.satellites(sats);
          continue;
        }
        LocationFix fix{};
        if (!fix_from_gpsd_line(text, &fix))
          continue;
        // A report with no time is a second after the one before.
        std::int64_t recorded = text.find("\"time\"") != std::string_view::npos
                                    ? fix.timestamp_ms
                                : previous == kNone ? 0
                                                    : previous + kDefaultGapMs;
        if (first == kNone) {
          first = recorded;
        } else {
          const std::int64_t gap = replay_gap_ms(previous, recorded);
          recorded = previous + gap;
          if (!pause(j, j.options.fast ? kFastStepMs : gap))
            return close(f);
        }
        previous = recorded;
        fix.timestamp_ms = start + offset + (recorded - first);
        if (!current(j))
          return close(f);
        if (j.sink)
          j.sink(fix);
        ++delivered;
      }
      if (delivered == 0) {
        log::w(kTag, "replay: {} has no position report", j.path);
        return close(f);
      }
      if (!j.options.loop) {
        log::i(kTag, "replay: {} ended after {} fix(es)", j.path, delivered);
        return close(f);
      }
      if (pass == 0)
        log::i(kTag, "replay: {} looping ({} fix(es) a pass)", j.path,
               delivered);
      offset += (previous - first) + kDefaultGapMs;
      std::rewind(f);
      if (!pause(j, j.options.fast ? kFastStepMs : kDefaultGapMs))
        return close(f);
    }
  }
  static void close(std::FILE* f) { std::fclose(f); }

  void run() {
    for (;;) {
      const Job j = job();
      if (!j.active) {
        wait(-1);
        continue;
      }
      log::i(kTag, "replay: {} at {} pace{}", j.path,
             j.options.fast ? "fast" : "the recorded",
             j.options.loop ? ", looping" : "");
      play(j);
      // Ended, or the job changed: wait for the next one.
      while (current(j))
        wait(-1);
    }
  }

  std::mutex m_;
  bool active_ = false;
  bool thread_started_ = false;
  std::uint64_t generation_ = 0;
  std::string path_;
  ReplayOptions options_;
  LocationSink sink_;
  SatelliteSink satellites_;
  NmeaSink nmea_;
  int wake_fd_ = -1;
};

class ReplaySource final : public LocationSource {
 public:
  ReplaySource(std::string path, ReplayOptions options)
      : path_(std::move(path)), options_(options) {}
  ~ReplaySource() override { stop(); }
  const char* name() const override { return "file"; }
  void set_satellite_sink(SatelliteSink sink) override {
    satellites_ = std::move(sink);
  }
  void set_nmea_sink(NmeaSink sink) override { nmea_ = std::move(sink); }
  bool start(LocationSink sink) override {
    started_ = true;
    ReplayWorker::instance().activate(path_, options_, std::move(sink),
                                      satellites_, nmea_);
    return true;
  }
  void stop() override {
    if (started_) {
      started_ = false;
      ReplayWorker::instance().deactivate();
    }
  }

 private:
  std::string path_;
  ReplayOptions options_;
  bool started_ = false;
  SatelliteSink satellites_;
  NmeaSink nmea_;
};

}  // namespace

bool parse_replay_spec(std::string_view spec,
                       std::string* path,
                       ReplayOptions* options) {
  const std::size_t q = spec.find('?');
  const std::string_view file = spec.substr(0, q);
  if (file.empty())
    return false;
  ReplayOptions o;
  if (q != std::string_view::npos) {
    std::string_view rest = spec.substr(q + 1);
    while (!rest.empty()) {
      const std::size_t sep = rest.find_first_of(",&");
      const std::string_view flag = rest.substr(0, sep);
      if (flag == "fast")
        o.fast = true;
      else if (flag == "realtime")
        o.fast = false;
      else if (flag == "loop")
        o.loop = true;
      else if (!flag.empty())
        return false;
      if (sep == std::string_view::npos)
        break;
      rest.remove_prefix(sep + 1);
    }
  }
  *path = std::string(file);
  *options = o;
  return true;
}

std::int64_t replay_gap_ms(std::int64_t previous_ms, std::int64_t this_ms) {
  const std::int64_t gap = this_ms - previous_ms;
  return gap > 0 && gap <= kMaxGapMs ? gap : kDefaultGapMs;
}

std::unique_ptr<LocationSource> make_replay_source(std::string path,
                                                   ReplayOptions options) {
  if (::access(path.c_str(), R_OK) != 0)
    return nullptr;
  return std::make_unique<ReplaySource>(std::move(path), options);
}

}  // namespace acl::svc::location
