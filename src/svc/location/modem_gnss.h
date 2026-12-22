// SPDX-License-Identifier: Apache-2.0
// Provenance: original; the org.freedesktop.ModemManager1.Modem.Location
// D-Bus interface from ModemManager's published interface reference. No
// GPL-3.0 sources.
//
// What a modem's satellite receiver says besides the position: its NMEA
// sentences, read from ModemManager once a second while the host's GeoClue2
// is the location source. GeoClue2 turns the receiver on and gives the
// position; it passes on neither the satellites nor the sentences, and it
// states the accuracy in three coarse steps. This reads them where GeoClue2
// itself does. It turns nothing on and asks for no privilege: with no modem,
// no ModemManager or a receiver that is off, it delivers nothing.
#ifndef ACL_SVC_LOCATION_MODEM_GNSS_H
#define ACL_SVC_LOCATION_MODEM_GNSS_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

#include "svc/location/location.h"

namespace acl::svc::location {

class ModemGnss {
 public:
  ModemGnss() = default;
  ~ModemGnss() { stop(); }
  ModemGnss(const ModemGnss&) = delete;
  ModemGnss& operator=(const ModemGnss&) = delete;

  // The sinks are called on this object's own thread. Idempotent.
  void start(SatelliteSink satellites, NmeaSink nmea);
  // Waits for the thread; no sink is called after it returns.
  void stop();
  void set_nmea_wanted(bool wanted) { nmea_wanted_ = wanted; }

  // The receiver's horizontal dilution of precision, when it had a fix in
  // the last few seconds. Any thread.
  bool fix_hdop(float* out) const;

 private:
  void run();

  SatelliteSink satellites_;
  NmeaSink nmea_;
  std::thread thread_;
  std::mutex m_;
  std::condition_variable wake_;
  bool stopping_ = false;  // under m_
  std::atomic<bool> nmea_wanted_{false};
  std::atomic<float> hdop_{0.0F};
  std::atomic<std::int64_t> hdop_at_ms_{0};  // steady clock; 0 for none
};

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_MODEM_GNSS_H
