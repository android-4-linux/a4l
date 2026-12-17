// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; sigaltstack as POSIX and the Linux manual page
// describe it. No GPL-3.0 sources.
//
// sigaltstack for the host side of the process: ART asks for a thread's
// alternate signal stack when the thread ends, and frees what it is given. An
// app's crash handler (breakpad, in Meta's apps) installs a stack of its own
// on ART's threads, through bionic and so not through here, and ART then freed
// memory the app had mapped. This one takes the place of glibc's for libart,
// and answers with the stack the host side itself set on the thread.
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
thread_local stack_t t_own;
thread_local bool t_set = false;
}  // namespace

extern "C" __attribute__((visibility("default"), used)) int sigaltstack(
    const stack_t* ss,
    stack_t* old) noexcept {
  stack_t before{};
  if (::syscall(SYS_sigaltstack, nullptr, &before) != 0)
    return -1;
  if (t_set)
    before = t_own;
  if (ss != nullptr) {
    const stack_t next = *ss;  // ss and old may be the same
    if (::syscall(SYS_sigaltstack, &next, nullptr) != 0)
      return -1;
    t_set = (next.ss_flags & SS_DISABLE) == 0;
    t_own = next;
  }
  if (old != nullptr)
    *old = before;
  return 0;
}
