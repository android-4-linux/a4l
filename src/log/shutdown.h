// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; POSIX sigaction(2), pthread_sigmask(3),
// sigwaitinfo(2), tgkill(2), _Exit(3) and dlsym(3). No GPL-3.0 sources.
#ifndef ACL_LOG_SHUTDOWN_H
#define ACL_LOG_SHUTDOWN_H

// Letting go of devices before the process ends.
//
// a4l ends a run the way Android ends an app: the process exits, and nothing
// is torn down first (shell/main.cpp says why the VM is not). The kernel then
// closes what the process held, while the process's other threads are inside
// those devices' drivers and are being killed there. Most drivers take that.
// A Raspberry Pi 4's VideoCore drivers, bcm2835 audio and codec, do not: a
// call interrupted that way left the service with a message it never
// answered, the process's last thread waited in the kernel for good, and the
// board had to be restarted.
//
// So what holds such a device says so here, with how to close it, and the
// process closes them itself, on one thread, before it exits: on SIGTERM and
// SIGINT, at the end of a run, and when the app ends itself. SIGKILL cannot
// be answered: whoever stops a4l asks first and kills after.
//
// The signal itself does the same harm. One sent to the process goes to any
// thread that does not block it, and a thread waiting in such a driver when
// it gets one has its wait cut short: the bcm2835 audio driver logged "failed
// on 2048 bytes transfer (status=-4)" at the moment a4l was sent SIGTERM, and
// did not play again until the board restarted. So SIGTERM and SIGINT are
// blocked in every thread, and one thread of a4l's own takes them with
// sigwaitinfo and does nothing else; a thread that calls into a driver blocks
// every signal it can.
//
// One list serves the whole process. libsoundpool.so carries its own copy of
// this code; both copies reach the executable's list through functions the
// executable exports by name, and a program that exports none uses its own.

#include <cstdint>

namespace acl::shutdown {

// Closes one device. Called once, on the thread that ends the process.
using Closer = void (*)(void* self);

// Adds a device to the list and returns what remove() takes. 0 when the
// process is already closing: `close` has then been called before add()
// returns, and the device is not listed.
std::uint64_t add(Closer close, void* self);

// Takes a device off the list. Returns once its closer is not running and
// will not be called: at once when it has not run, or when the caller is the
// closer itself; after the closer returns when another thread is in it. A
// device calls this first thing in its own close, before it takes any lock
// its closer takes.
void remove(std::uint64_t token);

// True once close_all() has begun.
bool closing();

// Calls every closer, the newest device first, and returns when the list is
// empty.
void close_all();

// How long exit_now() gives the closers.
inline constexpr int kGraceMs = 3000;

// Closes the devices and ends the process with `code`, flushing stdio on the
// way. Closers that have not returned after kGraceMs are left: the process
// ends then. A second call, from any thread, does not return and closes
// nothing a second time.
[[noreturn]] void exit_now(int code);

// First thing in main, before any other thread is made: blocks SIGTERM and
// SIGINT in the calling thread, so that every thread made after it, by it or
// by one it makes, starts with them blocked, and starts the one thread that
// takes them ("a4l-stop", with sigwaitinfo). From then on either ends the
// process through exit_now(0), from that thread. Opens no descriptor. A
// second call does nothing.
void begin();

// Sets the handler for SIGTERM and SIGINT again, which passes either on to
// "a4l-stop": a JVM sets its own while it starts (for its shutdown hooks) and
// lets its threads take them. Called once the VM is up. begin() calls it too.
void end_on_signals();

// For a thread that calls into a device driver: blocks every signal that can
// be blocked and that the thread does not raise itself by what it does (a
// fault, an abort). One that arrived while it waited in the driver would cut
// the wait short.
void keep_signals_out();

}  // namespace acl::shutdown

#endif  // ACL_LOG_SHUTDOWN_H
