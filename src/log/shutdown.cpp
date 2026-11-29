// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; POSIX sigaction(2), pthread_sigmask(3),
// sigwaitinfo(2), tgkill(2), _Exit(3) and dlsym(3). No GPL-3.0 sources.
#include "log/shutdown.h"

#include <dlfcn.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace acl::shutdown {
namespace {

struct Entry {
  std::uint64_t token = 0;
  Closer close = nullptr;
  void* self = nullptr;
  bool running = false;
  std::thread::id runner;
};

struct List {
  std::mutex mu;
  std::condition_variable changed;
  std::vector<Entry> entries;
  std::uint64_t next = 1;
  bool closing = false;
};

// Never destroyed: it is in use while the process ends.
List& list() {
  static List* const l = new List;
  return *l;
}

auto find(List& l, std::uint64_t token) {
  return std::find_if(l.entries.begin(), l.entries.end(),
                      [token](const Entry& e) { return e.token == token; });
}

std::uint64_t list_add(Closer close, void* self) {
  if (close == nullptr)
    return 0;
  List& l = list();
  {
    const std::lock_guard<std::mutex> lk(l.mu);
    if (!l.closing) {
      Entry e;
      e.token = l.next++;
      e.close = close;
      e.self = self;
      l.entries.push_back(e);
      return e.token;
    }
  }
  // Opened while the process was closing: nothing will come back for it.
  close(self);
  return 0;
}

void list_remove(std::uint64_t token) {
  if (token == 0)
    return;
  List& l = list();
  std::unique_lock<std::mutex> lk(l.mu);
  for (;;) {
    const auto it = find(l, token);
    if (it == l.entries.end())
      return;
    if (it->running && it->runner != std::this_thread::get_id()) {
      l.changed.wait(lk);
      continue;
    }
    l.entries.erase(it);
    l.changed.notify_all();
    return;
  }
}

bool list_closing() {
  List& l = list();
  const std::lock_guard<std::mutex> lk(l.mu);
  return l.closing;
}

void list_close_all() {
  List& l = list();
  std::unique_lock<std::mutex> lk(l.mu);
  l.closing = true;
  for (;;) {
    const auto it = std::find_if(l.entries.rbegin(), l.entries.rend(),
                                 [](const Entry& e) { return !e.running; });
    if (it == l.entries.rend()) {
      if (l.entries.empty())
        return;
      l.changed.wait(lk);  // another thread is closing what is left
      continue;
    }
    const std::uint64_t token = it->token;
    const Closer close = it->close;
    void* const self = it->self;
    it->running = true;
    it->runner = std::this_thread::get_id();
    lk.unlock();
    close(self);
    lk.lock();
    // Its own remove() may have taken it off already.
    if (const auto done = find(l, token); done != l.entries.end())
      l.entries.erase(done);
    l.changed.notify_all();
  }
}

}  // namespace
}  // namespace acl::shutdown

// The list by name, for a copy of this code in a library the executable loads.
extern "C" {
__attribute__((visibility("default"))) std::uint64_t acl_shutdown_add(
    void (*close)(void*),
    void* self) {
  return acl::shutdown::list_add(close, self);
}
__attribute__((visibility("default"))) void acl_shutdown_remove(
    std::uint64_t token) {
  acl::shutdown::list_remove(token);
}
__attribute__((visibility("default"))) int acl_shutdown_closing() {
  return acl::shutdown::list_closing() ? 1 : 0;
}
__attribute__((visibility("default"))) void acl_shutdown_close_all() {
  acl::shutdown::list_close_all();
}
}  // extern "C"

namespace acl::shutdown {
namespace {

struct Process {
  std::uint64_t (*add)(void (*)(void*), void*) = nullptr;
  void (*remove)(std::uint64_t) = nullptr;
  int (*closing)() = nullptr;
  void (*close_all)() = nullptr;
};

// The executable's functions where it exports them, this copy's otherwise.
const Process& process() {
  static const Process chosen = [] {
    Process p;
    p.add = reinterpret_cast<std::uint64_t (*)(void (*)(void*), void*)>(
        ::dlsym(RTLD_DEFAULT, "acl_shutdown_add"));
    p.remove = reinterpret_cast<void (*)(std::uint64_t)>(
        ::dlsym(RTLD_DEFAULT, "acl_shutdown_remove"));
    p.closing = reinterpret_cast<int (*)()>(
        ::dlsym(RTLD_DEFAULT, "acl_shutdown_closing"));
    p.close_all = reinterpret_cast<void (*)()>(
        ::dlsym(RTLD_DEFAULT, "acl_shutdown_close_all"));
    if (p.add == nullptr || p.remove == nullptr || p.closing == nullptr ||
        p.close_all == nullptr) {
      p.add = &acl_shutdown_add;
      p.remove = &acl_shutdown_remove;
      p.closing = &acl_shutdown_closing;
      p.close_all = &acl_shutdown_close_all;
    }
    return p;
  }();
  return chosen;
}

// The thread that takes SIGTERM and SIGINT, by its kernel thread id; 0 until
// it runs.
std::atomic<long> g_stop_tid{0};

// Runs on a thread that does not block the signal. Under ART there is none:
// every thread blocks both, and "a4l-stop" takes them with sigwaitinfo. A JVM
// lets its own threads take them; the signal is then passed on to "a4l-stop".
// It touches no thread-local, errno included (syscall() sets it only on
// failure), and has no local whose address is taken, so no stack guard is
// read.
extern "C" void on_end_signal(int sig) {
  (void)::syscall(SYS_tgkill, ::syscall(SYS_getpid), g_stop_tid.load(), sig);
}

extern "C" void on_end_signal_plain(int) {
  ::syscall(SYS_exit_group, 0);
}

// The signals a thread raises by what it does itself. Blocking them does not
// stop them; it only makes the kernel end the process outright.
constexpr int kRaised[] = {SIGSEGV, SIGBUS,  SIGFPE, SIGILL,
                           SIGTRAP, SIGABRT, SIGSYS};

void blockable(sigset_t* set) {
  sigfillset(set);
  for (const int s : kRaised)
    sigdelset(set, s);
}

void ends(sigset_t* set) {
  sigemptyset(set);
  sigaddset(set, SIGTERM);
  sigaddset(set, SIGINT);
}

// The thread that takes SIGTERM and SIGINT. It blocks every signal it can,
// the two as well, and waits for the two with sigwaitinfo, which takes one
// pending for the process as well as one sent to the thread. Once it has one
// it closes the devices, inside their drivers, where nothing can interrupt
// it.
void stop_thread(std::promise<void>* running) {
  ::pthread_setname_np(::pthread_self(), "a4l-stop");
  sigset_t mask;
  blockable(&mask);
  ::pthread_sigmask(SIG_SETMASK, &mask, nullptr);
  g_stop_tid.store(::syscall(SYS_gettid));
  running->set_value();
  sigset_t two;
  ends(&two);
  while (::sigwaitinfo(&two, nullptr) < 0) {
  }
  exit_now(0);
}

}  // namespace

std::uint64_t add(Closer close, void* self) {
  return process().add(close, self);
}

void remove(std::uint64_t token) {
  process().remove(token);
}

bool closing() {
  return process().closing() != 0;
}

void close_all() {
  process().close_all();
}

void exit_now(int code) {
  static std::atomic<bool> begun{false};
  if (begun.exchange(true)) {
    for (;;)
      ::pause();  // the first caller ends the process
  }
  try {
    std::thread([code] {
      std::this_thread::sleep_for(std::chrono::milliseconds(kGraceMs));
      std::_Exit(code);
    }).detach();
  } catch (...) {  // no thread to be had: the closers get no deadline
  }
  close_all();
  std::fflush(nullptr);
  std::_Exit(code);
}

void begin() {
  static std::atomic<bool> once{false};
  if (once.exchange(true))
    return;
  sigset_t two;
  ends(&two);
  // Blocked here first, so that every thread made from now on starts with
  // them blocked, "a4l-stop" included.
  ::pthread_sigmask(SIG_BLOCK, &two, nullptr);
  try {
    std::promise<void> running;
    std::future<void> up = running.get_future();
    std::thread([&running] { stop_thread(&running); }).detach();
    up.wait();
  } catch (...) {
    // No thread to take them: the process takes them as before.
    ::pthread_sigmask(SIG_UNBLOCK, &two, nullptr);
  }
  end_on_signals();
}

void end_on_signals() {
  struct sigaction sa{};
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  // With no thread to take them, a signal ends the process as it did before.
  sa.sa_handler = g_stop_tid.load() > 0 ? on_end_signal : on_end_signal_plain;
  ::sigaction(SIGTERM, &sa, nullptr);
  ::sigaction(SIGINT, &sa, nullptr);
}

void keep_signals_out() {
  sigset_t mask;
  blockable(&mask);
  ::pthread_sigmask(SIG_BLOCK, &mask, nullptr);
}

}  // namespace acl::shutdown
