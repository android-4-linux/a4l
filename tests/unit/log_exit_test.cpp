// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
//
// A thread that a4l leaves running can log while the process exits. The sink
// it writes to must still be there. A static object made before anything has
// logged is destroyed after all that the logger made, and logs from there.
#include <unistd.h>

#include <memory>
#include <string_view>

#include "log/log.h"

namespace {

bool g_gone = false;
bool g_wrote = false;

struct Counted final : acl::log::Sink {
  ~Counted() override { g_gone = true; }
  void write(acl::log::Level,
             std::string_view,
             std::string_view) noexcept override {
    g_wrote = true;
  }
};

struct Last {
  ~Last() {
    if (g_gone)
      ::_exit(1);
    g_wrote = false;
    acl::log::i("test", "logged while the process exits");
    if (!g_wrote)
      ::_exit(2);
  }
} g_last;

}  // namespace

int main() {
  acl::log::set_sink(std::make_shared<Counted>());
  return 0;
}
