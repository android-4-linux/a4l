// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l dev tool. No GPL-3.0 sources.
//
// Prints the host's modem as an app would see it. With a number of seconds it
// stays that long and prints each change. With "sms" after that it also tells
// of each SMS that comes, by its lengths: what it says is the user's.
//
// "send <number> <text>..." instead sends each text, with a report, and tells
// of the results. A real modem would send them, so it needs
// ACL_MODEM_PROBE_SEND=1 in the environment: it is for the test, which has a
// pretend ModemManager on a bus of its own.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>

#include "svc/modem/modem_backend.h"

namespace {

void print(const acl::modem::ModemState& s) {
  std::printf(
      "MODEM: present=%d sim=%d service=%d roaming=%d type=%d signal=%d "
      "data=%d call=%d "
      "network=%s/%s sim-operator=%s/%s\n",
      s.present, static_cast<int>(s.sim), static_cast<int>(s.service),
      s.roaming, s.network_type, s.signal_percent, static_cast<int>(s.data),
      static_cast<int>(s.call), s.network_operator.c_str(),
      s.network_operator_name.c_str(), s.sim_operator.c_str(),
      s.sim_operator_name.c_str());
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
  const int seconds = argc > 1 ? std::atoi(argv[1]) : 0;
  auto backend = acl::modem::make_modem_backend();
  std::printf("MODEM: backend %s\n", backend->name());
  print(backend->snapshot());
  backend->set_sink(print);
  if (argc > 2 && std::string_view(argv[2]) == "sms") {
    backend->set_sms_sink(
        {[] { return true; },
         [](const acl::modem::Sms& m) {
           std::printf("SMS: number %zu bytes, text %zu bytes, time %s\n",
                       m.number.size(), m.text.size(), m.time.c_str());
           std::fflush(stdout);
         }});
  }
  const char* may = std::getenv("ACL_MODEM_PROBE_SEND");
  if (argc > 4 && std::string_view(argv[2]) == "send" && may != nullptr &&
      std::string_view(may) == "1") {
    backend->set_report_sink([](const acl::modem::SmsReport& r) {
      std::printf("REPORT: id=%d status=%d\n", r.id, r.status);
      std::fflush(stdout);
    });
    for (int i = 4; i < argc; ++i) {
      const auto got = backend->send_sms({argv[3], argv[i], "", i - 3});
      std::printf("SENT: id=%d result=%d\n", i - 3, static_cast<int>(got));
      std::fflush(stdout);
    }
  }
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  backend->set_sink({});
  backend->set_sms_sink({});
  backend->set_report_sink({});
  return 0;
}
