// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; promotes
// tools/ndk-loader-spike/bionic_bootstrap.cpp (proven Stage 0b,
// docs/ndk-scope.md) into src/. Bootstrap contract read from AOSP bionic linker
// source (Apache-2.0): linker/linker_main.cpp (__linker_init standalone path),
// libc/bionic/__libc_init_main_thread.cpp (permanent-TCB migration),
// private/KernelArgumentBlock.h. The two-libc %fs technique is the class of
// thing libhybris (Apache-2.0) does; not vendored. No GPL-3.0 sources.
//
// The whole TU is built -fno-stack-protector (see meson.build): the
// thread-pointer swap changes %fs, and the stack canary lives at %fs:0x28 — a
// mid-function change would false-fail the check.

#include "ndk/bionic_runtime.h"

#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

// Generated from the private headers of the bionic a4l stages
// (tools/gen-bionic-offsets.sh) — attach_current_thread lays out a bionic TCB
// with these. Defines ACL_BIONIC_OFFSETS_AVAILABLE 0 when no AOSP was present
// at build time, and attach then compiles out.
#include "bionic_offsets.h"

// The layout is one architecture's. A header measured for the other one
// compiles and then builds a TCB with every field in the wrong place.
#if ACL_BIONIC_OFFSETS_AVAILABLE
#if defined(__aarch64__) && !defined(ACL_BIONIC_OFFSETS_FOR_AARCH64)
#error "bionic_offsets.h was not measured for aarch64"
#elif defined(__x86_64__) && !defined(ACL_BIONIC_OFFSETS_FOR_X86_64)
#error "bionic_offsets.h was not measured for x86_64"
#endif
#endif

#include <atomic>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(__x86_64__) || defined(__aarch64__)
#include <sys/auxv.h>
#include <sys/syscall.h>

#include <fcntl.h>
#include <ucontext.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#endif
#include <sys/prctl.h>
#if defined(__x86_64__)
#include <asm/prctl.h>
#endif
#if defined(__aarch64__)
#ifndef PR_SET_TAGGED_ADDR_CTRL
#define PR_SET_TAGGED_ADDR_CTRL 55
#endif
#ifndef PR_TAGGED_ADDR_ENABLE
#define PR_TAGGED_ADDR_ENABLE (1UL << 0)
#endif
#endif

#include "gfx/egl_attribs.h"
#include "log/log.h"
#include "ndk/lib_image.h"
#include "ndk/thread_pointer.h"

namespace acl::ndk {
namespace {

// A diagnostic line to stderr from a signal handler or a crash path: only
// write(2), all of it or as much as goes. There is nobody to tell if it fails.
[[maybe_unused]] void write_stderr(const char* p, std::size_t n) {
  while (n > 0) {
    const ssize_t w = ::write(2, p, n);
    if (w <= 0)
      return;
    p += w;
    n -= static_cast<std::size_t>(w);
  }
}
constexpr std::string_view kTag = "acl.ndk";

#if defined(__aarch64__)
// bionic's allocator puts a tag in the top byte of every heap pointer once the
// kernel has accepted PR_SET_TAGGED_ADDR_CTRL, and the kernel takes a tagged
// pointer in a system call only from a thread that has the setting. It is
// per thread and inherited by new threads. bionic asks for it on the thread
// that bootstraps the linker, which in a4l is the first System.loadLibrary:
// ART's threads exist by then, and a native running on one of them got EFAULT
// from chmod() on a path it had allocated. So ask before main, while the
// process has one thread. A kernel without the call refuses bionic too, and
// bionic then leaves its pointers untagged.
__attribute__((constructor)) void enable_tagged_addresses() {
  ::prctl(PR_SET_TAGGED_ADDR_CTRL, PR_TAGGED_ADDR_ENABLE, 0, 0, 0);
}
#endif

// Reached when bionic code is about to run on a thread that has no bionic TCB —
// from the down-call trampoline (which checks the slot before swapping, so it
// is still on the caller's glibc %fs, and plain host calls are safe here) or
// from RunScope. It must not return. Continuing would run bionic code on
// another thread's TCB and, worse, return with THAT thread's glibc %fs
// installed, detaching the caller from its own TLS. Not a theoretical worry:
// ART's Thread::Current() is a TLS read, so the process dies later inside the
// GC ("Check failed: self == thread") with nothing pointing back here. Fail at
// the call instead.
[[noreturn]] void acl_ndk_unattached() {
  // A raw write: one caller (an up-call that finds no pairing) is on the
  // bionic thread pointer, where the logger's malloc faulted before this
  // message was out.
  static const char m[] =
      "E/acl.ndk: bionic code reached on a thread with no bionic TCB, or a "
      "call back up from one with no glibc pairing. Threads must be attached "
      "first (BionicRuntime::attach_current_thread; see docs/ndk-scope.md). "
      "Aborting rather than corrupting this thread's TLS.\n";
  (void)syscall(SYS_write, 2, m, sizeof(m) - 1);
  std::abort();
}
}  // namespace

// Whether the 64-bit ELF at `path` names any of `names` (`n` of them) as a
// DT_NEEDED library. Reads the section headers, each offset checked against
// the file's size: an app's library is data from the APK.
static bool elf_needs_any(const char* path, const char* const* names, int n) {
  const std::optional<LibImage> image = LibImage::open(path);
  if (!image || image->size() < sizeof(Elf64_Ehdr))
    return false;
  const std::uint8_t* f = image->data();
  const std::uint64_t size = image->size();
  const auto& eh = *reinterpret_cast<const Elf64_Ehdr*>(f);
  bool found = false;
  if (std::memcmp(f, ELFMAG, SELFMAG) == 0 &&
      eh.e_ident[EI_CLASS] == ELFCLASS64 && eh.e_shoff && eh.e_shoff <= size &&
      std::uint64_t(eh.e_shnum) <= (size - eh.e_shoff) / sizeof(Elf64_Shdr)) {
    const auto* sh = reinterpret_cast<const Elf64_Shdr*>(f + eh.e_shoff);
    for (int i = 0; i < eh.e_shnum && !found; ++i) {
      if (sh[i].sh_type != SHT_DYNAMIC || sh[i].sh_link >= eh.e_shnum)
        continue;
      const Elf64_Shdr& ss = sh[sh[i].sh_link];
      if (sh[i].sh_offset > size || sh[i].sh_size > size - sh[i].sh_offset ||
          ss.sh_offset > size || ss.sh_size > size - ss.sh_offset)
        continue;
      const auto* dyn = reinterpret_cast<const Elf64_Dyn*>(f + sh[i].sh_offset);
      const std::size_t ndyn = sh[i].sh_size / sizeof(Elf64_Dyn);
      const char* str = reinterpret_cast<const char*>(f + ss.sh_offset);
      for (std::size_t d = 0; d < ndyn && dyn[d].d_tag != DT_NULL && !found;
           ++d) {
        if (dyn[d].d_tag != DT_NEEDED || dyn[d].d_un.d_val >= ss.sh_size)
          continue;
        const char* name = str + dyn[d].d_un.d_val;
        const std::size_t room = ss.sh_size - dyn[d].d_un.d_val;
        if (::strnlen(name, room) == room)
          continue;  // not terminated inside the string table
        for (int k = 0; k < n && !found; ++k)
          found = std::strcmp(name, names[k]) == 0;
      }
    }
  }
  return found;
}

bool is_bionic_elf(const char* path) {
  // Bionic libs DT_NEEDED "libc.so"; glibc libs DT_NEEDED "libc.so.6". That
  // soname is the reliable discriminator for routing app libs (bionic →
  // BionicRuntime) vs a4l's own glibc supplemental libs.
  static const char* const kLibc[] = {"libc.so"};
  return elf_needs_any(path, kLibc, 1);
}

BionicConfig BionicConfig::from_env() {
  BionicConfig c;
  if (const char* v = std::getenv("ACL_BIONIC_LINKER"))
    c.linker = v;
  if (const char* v = std::getenv("ACL_BIONIC_SYSROOT"))
    c.sysroot = v;
  if (const char* v = std::getenv("ACL_BIONIC_STUB"))
    c.stub = v;
  // The app's own lib/<abi> dir, exported by `a4l run` (and settable by hand
  // for the probe): a real app's libs mostly NEED each other — React Native's
  // libjsi.so needs the libc++_shared.so shipped beside it — so without this
  // the sysroot alone cannot resolve them.
  if (const char* v = std::getenv("ACL_BIONIC_APP_LIBS");
      v != nullptr && *v != '\0')
    c.extra_lib_paths.emplace_back(v);
  return c;
}

bool BionicConfig::valid(std::string* why) const {
  auto bad = [&](std::string m) {
    if (why)
      *why = std::move(m);
    return false;
  };
  namespace fs = std::filesystem;
  for (const auto* p : {&linker, &sysroot, &stub}) {
    if (p->empty())
      return bad(
          "bionic runtime path unset (ACL_BIONIC_LINKER/_SYSROOT/_STUB)");
    if (!fs::path(*p).is_absolute())
      return bad("bionic runtime path not absolute: " + *p);
    std::error_code ec;
    if (!fs::exists(fs::path(*p), ec))
      return bad("bionic runtime path missing: " + *p);
  }
  return true;
}

#if defined(__x86_64__) || defined(__aarch64__)

// ── The linker bootstrap, common to the hosts it runs on ──────────────────
// Map Android's linker, hand it a synthetic kernel argument block, and call
// its __linker_init as a function. What differs between hosts is the thread
// pointer register and the instruction that returns: the rest is ELF and
// auxv, which read the same on both.
namespace {

#if defined(__x86_64__)
std::uintptr_t tp_get() {
  std::uintptr_t v = 0;
  syscall(SYS_arch_prctl, ARCH_GET_FS, &v);
  return v;
}
void tp_set(std::uintptr_t v) {
  syscall(SYS_arch_prctl, ARCH_SET_FS, v);
}
constexpr std::uint8_t kRetInsn[] = {0xC3};  // ret
#else
// TPIDR_EL0 is the thread pointer, and EL0 may write it. The compiler takes it
// for constant across a function, so nothing between a tp_set and the tp_set
// that undoes it may touch a thread-local of either libc.
std::uintptr_t tp_get() {
  std::uintptr_t v = 0;
  asm volatile("mrs %0, tpidr_el0" : "=r"(v));
  return v;
}
void tp_set(std::uintptr_t v) {
  asm volatile("msr tpidr_el0, %0" : : "r"(v));
}
constexpr std::uint8_t kRetInsn[] = {0xC0, 0x03, 0x5F, 0xD6};  // ret
#endif

// The thread pointer read and written in place: one instruction, no call and
// no clobbered register beyond the operand. x86_64 has FSGSBASE for it.
[[maybe_unused]] inline std::uintptr_t tp_read() {
  std::uintptr_t v;
#if defined(__x86_64__)
  asm volatile("rdfsbase %0" : "=r"(v));
#else
  asm volatile("mrs %0, tpidr_el0" : "=r"(v));
#endif
  return v;
}
[[maybe_unused]] inline void tp_write(std::uintptr_t v) {
#if defined(__x86_64__)
  asm volatile("wrfsbase %0" : : "r"(v));
#else
  asm volatile("msr tpidr_el0, %0" : : "r"(v));
#endif
}

// The program counter a signal interrupted.
[[maybe_unused]] std::uintptr_t uc_pc(const ucontext_t& uc) {
#if defined(__x86_64__)
  return static_cast<std::uintptr_t>(uc.uc_mcontext.gregs[REG_RIP]);
#else
  return static_cast<std::uintptr_t>(uc.uc_mcontext.pc);
#endif
}

// The page size is the host's: 4 KiB on x86_64, and 4, 16 or 64 KiB on arm64.
std::uintptr_t boot_page() {
  static const auto size = static_cast<std::uintptr_t>(::sysconf(_SC_PAGESIZE));
  return size;
}
std::uintptr_t boot_page_down(std::uintptr_t v) {
  return v & ~(boot_page() - 1);
}
std::uintptr_t boot_page_up(std::uintptr_t v) {
  return boot_page_down(v + boot_page() - 1);
}

struct Mapped {
  std::uintptr_t base = 0, entry = 0, phdr = 0;
  std::uint16_t phnum = 0;
};

bool map_pie(const char* path, Mapped& out) {
  int fd = ::open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return false;
  Elf64_Ehdr eh{};
  if (::pread(fd, &eh, sizeof(eh), 0) != (ssize_t)sizeof(eh)) {
    ::close(fd);
    return false;
  }
  Elf64_Phdr ph[64];
  if (eh.e_phnum > 64) {
    ::close(fd);
    return false;
  }
  const std::size_t ph_bytes = eh.e_phnum * sizeof(Elf64_Phdr);
  if (::pread(fd, ph, ph_bytes, eh.e_phoff) != static_cast<ssize_t>(ph_bytes)) {
    ::close(fd);
    return false;
  }
  std::uintptr_t maxv = 0;
  for (int i = 0; i < eh.e_phnum; ++i)
    if (ph[i].p_type == PT_LOAD)
      maxv = std::max<std::uintptr_t>(maxv, ph[i].p_vaddr + ph[i].p_memsz);
  if (maxv == 0) {  // nothing to load
    ::close(fd);
    return false;
  }
  void* base = ::mmap(nullptr, boot_page_up(maxv), PROT_NONE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) {
    ::close(fd);
    return false;
  }
  const auto b = reinterpret_cast<std::uintptr_t>(base);
  for (int i = 0; i < eh.e_phnum; ++i) {
    const Elf64_Phdr& p = ph[i];
    if (p.p_type != PT_LOAD)
      continue;
    const std::uintptr_t start = b + p.p_vaddr, astart = boot_page_down(start);
    const off_t aoff = static_cast<off_t>(boot_page_down(p.p_offset));
    const std::size_t fmap = (start - astart) + p.p_filesz;
    const int prot = (p.p_flags & PF_R ? PROT_READ : 0) |
                     (p.p_flags & PF_W ? PROT_WRITE : 0) |
                     (p.p_flags & PF_X ? PROT_EXEC : 0);
    if (fmap > 0 &&
        ::mmap(reinterpret_cast<void*>(astart), fmap, prot | PROT_WRITE,
               MAP_PRIVATE | MAP_FIXED, fd, aoff) == MAP_FAILED) {
      ::close(fd);
      return false;
    }
    const std::uintptr_t file_end = start + p.p_filesz,
                         mem_end = start + p.p_memsz;
    if (mem_end > file_end) {
      const std::uintptr_t tail = std::min(boot_page_up(file_end), mem_end);
      if (tail > file_end)
        std::memset(reinterpret_cast<void*>(file_end), 0, tail - file_end);
      if (boot_page_up(file_end) < boot_page_up(mem_end) &&
          ::mmap(reinterpret_cast<void*>(boot_page_up(file_end)),
                 boot_page_up(mem_end) - boot_page_up(file_end),
                 prot | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1,
                 0) == MAP_FAILED) {
        ::close(fd);
        return false;
      }
    }
    if (!(prot & PROT_WRITE) && fmap > 0)
      ::mprotect(reinterpret_cast<void*>(astart), boot_page_up(fmap), prot);
  }
  ::close(fd);
  out.base = b;
  out.entry = b + eh.e_entry;
  out.phdr = b + eh.e_phoff;
  out.phnum = eh.e_phnum;
  return true;
}

std::uintptr_t find_sym(const char* path,
                        std::uintptr_t base,
                        const char* name) {
  int fd = ::open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  const off_t sz = ::lseek(fd, 0, SEEK_END);
  void* m = ::mmap(nullptr, sz, PROT_READ, MAP_PRIVATE, fd, 0);
  ::close(fd);
  if (m == MAP_FAILED)
    return 0;
  const auto* f = reinterpret_cast<const std::uint8_t*>(m);
  const auto& eh = *reinterpret_cast<const Elf64_Ehdr*>(f);
  const auto* sh = reinterpret_cast<const Elf64_Shdr*>(f + eh.e_shoff);
  std::uintptr_t result = 0;
  for (int i = 0; i < eh.e_shnum && result == 0; ++i) {
    if (sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM)
      continue;
    const auto* sym = reinterpret_cast<const Elf64_Sym*>(f + sh[i].sh_offset);
    const char* str =
        reinterpret_cast<const char*>(f + sh[sh[i].sh_link].sh_offset);
    for (std::size_t s = 0, n = sh[i].sh_size / sizeof(Elf64_Sym); s < n; ++s)
      if (sym[s].st_value && std::strcmp(str + sym[s].st_name, name) == 0) {
        result = base + sym[s].st_value;
        break;
      }
  }
  ::munmap(m, sz);
  return result;
}

// Synthetic KernelArgumentBlock + environment storage (single-bootstrap →
// static is fine).
std::uintptr_t g_block[256];
char g_argv0[] = "acl-linker64";
char g_ldpath[4096];
// What bionic's own code reads from its environment, taken from this
// process's. Its time zone loader looks for tzdata under these three, and a
// libc built for a host (the arm64 one a4l stages) aborts in gmtime_r and
// localtime_r when one of them is not set.
constexpr const char* kBionicEnv[] = {"ANDROID_DATA", "ANDROID_TZDATA_ROOT",
                                      "ANDROID_ROOT"};
char g_env[std::size(kBionicEnv)][4096 + 32];
// The zone it reads from TZ, as a4l run sets it from the host's. Without it
// bionic's localtime is GMT: an app's clock read UTC. Passed only when set.
// A change of the host's zone is written over it in place (set_bionic_tz):
// bionic's localtime reads TZ on each call and reloads when it differs, and an
// app that copied its environment (bionic's setenv does, to add a name) still
// points here. The last byte is never written, so it stays the terminator.
char g_tz_env[128];
std::atomic<bool> g_tz_placed{false};
// The host's locale, which libandroid's AConfiguration reports as the user's
// language and country (SDL2 reads it there). Passed only when set; a value
// too long for its slot ("de_AT.UTF-8" is 11) is left out.
constexpr const char* kLocaleEnv[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
char g_locale_env[std::size(kLocaleEnv)][96];

void* build_kab(const Mapped& lk,
                const char* stub_path,
                const std::string& ld) {
  std::snprintf(g_ldpath, sizeof(g_ldpath), "LD_LIBRARY_PATH=%s", ld.c_str());
  std::size_t k = 0;
  g_block[k++] = 2;
  g_block[k++] = reinterpret_cast<std::uintptr_t>(g_argv0);
  g_block[k++] = reinterpret_cast<std::uintptr_t>(const_cast<char*>(stub_path));
  g_block[k++] = 0;
  g_block[k++] = reinterpret_cast<std::uintptr_t>(g_ldpath);
  for (std::size_t i = 0; i < std::size(kBionicEnv); ++i) {
    // Not set here (a probe with no runtime around it): a directory that is
    // not there, so the lookup fails and not the process.
    const char* value = std::getenv(kBionicEnv[i]);
    if (value == nullptr || value[0] == '\0' ||
        std::strlen(value) >= sizeof(g_env[i]) - 32)
      value = "/nonexistent";
    std::snprintf(g_env[i], sizeof(g_env[i]), "%s=%s", kBionicEnv[i], value);
    g_block[k++] = reinterpret_cast<std::uintptr_t>(g_env[i]);
  }
  if (const char* tz = std::getenv("TZ");
      tz != nullptr && *tz != '\0' && std::strlen(tz) + 4 <= sizeof(g_tz_env)) {
    std::snprintf(g_tz_env, sizeof(g_tz_env), "TZ=%s", tz);
    g_block[k++] = reinterpret_cast<std::uintptr_t>(g_tz_env);
    g_tz_placed = true;
  }
  for (std::size_t i = 0; i < std::size(kLocaleEnv); ++i) {
    const char* v = std::getenv(kLocaleEnv[i]);
    if (v == nullptr || *v == '\0')
      continue;
    // NAME=value, copied by length: the fit is checked here, and snprintf's
    // own check of the same thing is a truncation warning at -O2.
    const std::size_t name_len = std::strlen(kLocaleEnv[i]);
    const std::size_t value_len = std::strlen(v);
    if (name_len + value_len + 2 > sizeof(g_locale_env[i]))
      continue;
    std::memcpy(g_locale_env[i], kLocaleEnv[i], name_len);
    g_locale_env[i][name_len] = '=';
    std::memcpy(g_locale_env[i] + name_len + 1, v, value_len + 1);
    g_block[k++] = reinterpret_cast<std::uintptr_t>(g_locale_env[i]);
  }
  g_block[k++] = 0;
  auto aux = [&](std::uint64_t t, std::uint64_t v) {
    g_block[k++] = t;
    g_block[k++] = v;
  };
  aux(AT_PAGESZ, boot_page());
  aux(AT_CLKTCK, getauxval(AT_CLKTCK));
  aux(AT_HWCAP, getauxval(AT_HWCAP));
  aux(AT_HWCAP2, getauxval(AT_HWCAP2));
  aux(AT_SYSINFO_EHDR, getauxval(AT_SYSINFO_EHDR));
  aux(AT_RANDOM, getauxval(AT_RANDOM));
  aux(AT_PLATFORM, getauxval(AT_PLATFORM));
  aux(AT_SECURE, 0);
  aux(AT_UID, getuid());
  aux(AT_EUID, geteuid());
  aux(AT_GID, getgid());
  aux(AT_EGID, getegid());
  aux(AT_FLAGS, 0);
  aux(AT_EXECFN, reinterpret_cast<std::uintptr_t>(g_argv0));
  aux(AT_BASE, lk.base);
  aux(AT_PHDR, lk.phdr);
  aux(AT_PHNUM, lk.phnum);
  aux(AT_ENTRY, lk.entry);
  aux(AT_NULL, 0);
  return g_block;
}

// The signals bionic's crash handler takes over during the bootstrap.
// linker_main calls linker_debuggerd_init(), whose
// debuggerd_register_handlers() (system/core/debuggerd/include/
// debuggerd/handler.h) sigaction()s exactly this set. BIONIC_SIGNAL_DEBUGGER is
// bionic's
// __SIGRTMIN + 3; __SIGRTMIN is the kernel's 32, so the raw number is 35 —
// glibc's SIGRTMIN macro is 34 (it reserves 32/33 for NPTL) and would restore
// the wrong signal, hence the literal.
constexpr int kBionicSignals[] = {SIGABRT,   SIGBUS, SIGFPE,  SIGILL, SIGSEGV,
                                  SIGSTKFLT, SIGSYS, SIGTRAP, 32 + 3};

// Bootstrap the linker; on success fill the loader fn ptrs and the bionic
// thread pointer. Returns true/false. The thread pointer (%fs on x86_64,
// TPIDR_EL0 on arm64) and the host's signal state, see below, are restored to
// glibc/host before returning.
bool bootstrap_linker(const BionicConfig& cfg,
                      std::uintptr_t* out_bionic_fs,
                      void** out_dlopen,
                      void** out_dlsym,
                      void** out_dlerror,
                      void** out_shared_globals) {
  Mapped lk;
  if (!map_pie(cfg.linker.c_str(), lk))
    return false;
  const std::uintptr_t init_addr =
      find_sym(cfg.linker.c_str(), lk.base, "__dl___linker_init");
  void* dlopen_a = reinterpret_cast<void*>(
      find_sym(cfg.linker.c_str(), lk.base, "__dl___loader_dlopen"));
  void* dlsym_a = reinterpret_cast<void*>(
      find_sym(cfg.linker.c_str(), lk.base, "__dl___loader_dlsym"));
  void* dlerror_a = reinterpret_cast<void*>(
      find_sym(cfg.linker.c_str(), lk.base, "__dl___loader_dlerror"));
  if (!init_addr || !dlopen_a || !dlsym_a)
    return false;

  std::string ld = cfg.sysroot;
  for (const std::string& p : cfg.extra_lib_paths) {
    ld += ':';
    ld += p;
  }
  void* kab = build_kab(lk, cfg.stub.c_str(), ld);

  // Signal state is HOST state, and the linker's init claims two pieces of it
  // for bionic:
  //   1. the crash handlers (linker_debuggerd_init -> kBionicSignals above),
  //   and
  //   2. THIS thread's sigaltstack — __libc_init_main_thread_late ->
  //   __init_additional_stacks ->
  //      __init_alternate_signal_stack (bionic/libc/bionic/pthread_create.cpp)
  //      mmaps a guarded SIGNAL_STACK_SIZE region and sigaltstack()s it in.
  // a4l must keep both. ART installs its own SIGSEGV handler (implicit null
  // checks are SEGVs it fixes up), and on host
  // art::Thread::TearDownAlternateSignalStack (art/runtime/thread_linux.cc)
  // reads back whatever sigaltstack is installed and `delete[]`s it — with
  // bionic's mmap there, ART shutdown free()s a bionic guard-page address and
  // SIGSEGVs. So snapshot the host's signal state, let the linker do as it
  // likes, then put it back: a4l stays the crash handler and the owner of its
  // own alt stack. Bionic's handlers/stack stay mapped, just unreferenced — a
  // bionic crash is then reported by the host, which is what we want from a
  // translation layer anyway.
  stack_t saved_ss{};
  const bool have_ss = ::sigaltstack(nullptr, &saved_ss) == 0;
  struct sigaction saved_sa[std::size(kBionicSignals)];
  bool have_sa[std::size(kBionicSignals)];
  for (std::size_t i = 0; i < std::size(kBionicSignals); ++i)
    have_sa[i] = ::sigaction(kBionicSignals[i], nullptr, &saved_sa[i]) == 0;

  // Restoring the handlers afterwards is not enough: between the linker's
  // sigaction calls and the restore below, bionic's crash handler is the
  // process's SIGSEGV handler. The bootstrap often runs on a worker (the app's
  // first System.loadLibrary), and an implicit null check on any other thread
  // in that window goes to bionic's handler and kills the process instead of
  // becoming a NullPointerException. So keep the linker from installing them
  // at all: make linker_debuggerd_init() return at once. It is a void function
  // that only registers the handlers. Without the symbol (a stripped linker)
  // the restore below is all there is.
  if (const std::uintptr_t dbg = find_sym(cfg.linker.c_str(), lk.base,
                                          "__dl__Z21linker_debuggerd_initv");
      dbg != 0) {
    const std::uintptr_t page = boot_page_down(dbg);
    // The instruction can end on the next page.
    const std::size_t span = boot_page_up(dbg + sizeof(kRetInsn)) - page;
    if (::mprotect(reinterpret_cast<void*>(page), span,
                   PROT_READ | PROT_WRITE) == 0) {
      std::memcpy(reinterpret_cast<void*>(dbg), kRetInsn, sizeof(kRetInsn));
      ::mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_EXEC);
      __builtin___clear_cache(reinterpret_cast<char*>(dbg),
                              reinterpret_cast<char*>(dbg) + sizeof(kRetInsn));
      log::i(kTag, "linker crash handlers not installed (host keeps SIGSEGV)");
    }
  }

  const std::uintptr_t glibc_fs = tp_get();
  reinterpret_cast<std::uintptr_t (*)(void*)>(init_addr)(
      kab);  // sets the thread pointer -> permanent bionic TCB
  *out_bionic_fs = tp_get();
  tp_set(glibc_fs);

  // Back on the glibc thread pointer, so these libc calls are safe again.
  for (std::size_t i = 0; i < std::size(kBionicSignals); ++i)
    if (have_sa[i])
      ::sigaction(kBionicSignals[i], &saved_sa[i], nullptr);
  if (have_ss)
    ::sigaltstack(&saved_ss,
                  nullptr);  // SS_DISABLE when the host had none: still correct

  *out_dlopen = dlopen_a;
  *out_dlsym = dlsym_a;
  *out_dlerror = dlerror_a;
  // The linker's view of libc's shared globals — the static TLS layout + module
  // table that attach_current_thread needs. libc itself imports this symbol
  // from the linker.
  *out_shared_globals = reinterpret_cast<void*>(
      find_sym(cfg.linker.c_str(), lk.base, "__loader_shared_globals"));
  return true;
}

// ── What an attached thread has, on either host ───────────────────────────
// The calling thread's bionic thread pointer, or 0 when the thread has never
// been attached (see the x86_64 section for why it is initial-exec).
__thread __attribute__((tls_model("initial-exec"))) std::uintptr_t t_bionic_fs =
    0;

// bionic %fs -> glibc %fs, for the up-call thunks. An up-call happens under
// bionic %fs, where a glibc __thread slot is unreachable (that is the whole
// point of the boundary), so the pairing cannot live in glibc TLS like
// t_bionic_fs does. It is registered per attached thread and only ever appended
// to, so a reader needs no lock; there are as many entries as threads that run
// native code, and a linear scan of those is cheaper than the %fs swaps around
// it.
struct FsPair {
  std::atomic<std::uintptr_t> bionic_fs{0};
  std::uintptr_t glibc_fs = 0;
};
constexpr int kMaxAttached = 256;
FsPair g_fs_pairs[kMaxAttached];
// The down-call trampoline's epilogue scans g_fs_pairs in hand-written asm
// (16-byte stride, glibc_fs at +8) to recover the caller's glibc %fs — keep the
// layout it assumes.
static_assert(sizeof(FsPair) == 16, "trampoline scan assumes a 16-byte FsPair");
static_assert(offsetof(FsPair, glibc_fs) == 8,
              "trampoline scan assumes glibc_fs at +8");
std::atomic<int> g_fs_pair_count{0};
// In bionic_fs while a thread that has claimed a free slot fills it in. No
// thread pointer has this value, so no lookup matches it.
constexpr std::uintptr_t kFsPairClaimed = 1;

void register_fs_pair(std::uintptr_t bionic_fs, std::uintptr_t glibc_fs) {
  // The lowest free slot, so one a detached thread left behind is used again:
  // threads come and go, and an append-only table would run out under any
  // thread churn. Only the owning thread clears its own entry, so a reader
  // that matched `bionic_fs` cannot have it freed underneath — it is that
  // thread doing the reading.
  //
  // A slot is claimed by compare-and-swap before anything is written to it,
  // whether it is a reused one or the next past the count. It used to be
  // written first, in two ways that let threads registering at once take each
  // other's slot. A reused slot's glibc_fs was written before the swap that
  // claimed it, so the winner could be published beside the loser's glibc_fs:
  // two threads then called into the host on one glibc thread pointer, and
  // glibc's per-thread malloc cache aborted with a double free. And a new
  // slot was counted before it was filled, so another thread saw it as free,
  // took it, and was then overwritten: its next call into the host found no
  // pairing and aborted as unattached.
  for (int i = 0; i < kMaxAttached; ++i) {
    std::uintptr_t expected = 0;
    if (!g_fs_pairs[i].bionic_fs.compare_exchange_strong(
            expected, kFsPairClaimed, std::memory_order_acquire,
            std::memory_order_relaxed))
      continue;
    g_fs_pairs[i].glibc_fs = glibc_fs;
    g_fs_pairs[i].bionic_fs.store(
        bionic_fs, std::memory_order_release);  // publishes the entry
    // The lookups stop at the count, so it covers the slot before this
    // thread, the entry's only reader by bionic_fs, can look itself up.
    int n = g_fs_pair_count.load(std::memory_order_relaxed);
    while (n < i + 1 && !g_fs_pair_count.compare_exchange_weak(
                            n, i + 1, std::memory_order_release,
                            std::memory_order_relaxed)) {
    }
    return;
  }
  log::e(kTag,
         "more than {} threads attached to bionic at once; cannot track this "
         "one's glibc %fs",
         kMaxAttached);
  std::abort();  // an untracked thread would up-call onto another thread's TLS
}

// Called from the exiting thread's own destructor, before its TCB is unmapped —
// so the address cannot be recycled by a later mmap while a stale entry still
// names it.
void unregister_fs_pair(std::uintptr_t bionic_fs) {
  const int n = g_fs_pair_count.load(std::memory_order_acquire);
  for (int i = 0; i < n && i < kMaxAttached; ++i)
    if (g_fs_pairs[i].bionic_fs.load(std::memory_order_acquire) == bionic_fs) {
      g_fs_pairs[i].bionic_fs.store(
          0, std::memory_order_release);  // frees the slot for reuse
      return;
    }
}

std::uintptr_t glibc_fs_for(std::uintptr_t bionic_fs) {
  const int n = g_fs_pair_count.load(std::memory_order_acquire);
  for (int i = 0; i < n && i < kMaxAttached; ++i)
    if (g_fs_pairs[i].bionic_fs.load(std::memory_order_acquire) == bionic_fs)
      return g_fs_pairs[i].glibc_fs;
  return 0;
}

// Reverse of glibc_fs_for: the bionic %fs paired to a given glibc %fs, or 0 if
// none. A glibc %fs is the glibc side of at most one live pairing (a donor is
// claimed once and never shared, and an ART thread has one bionic TCB), so the
// match is unambiguous. Used by the down-call attach to recover a bionic-born
// thread's ORIGINAL bionic TCB instead of minting a second one (see
// attach_current_thread).
std::uintptr_t bionic_fs_for(std::uintptr_t glibc_fs) {
  const int n = g_fs_pair_count.load(std::memory_order_acquire);
  for (int i = 0; i < n && i < kMaxAttached; ++i) {
    const std::uintptr_t b =
        g_fs_pairs[i].bionic_fs.load(std::memory_order_acquire);
    // A claimed slot still holds the glibc_fs of the thread that left it.
    if (b != 0 && b != kFsPairClaimed && g_fs_pairs[i].glibc_fs == glibc_fs)
      return b;
  }
  return 0;
}

struct AttachedThread {
  void* tls_block = nullptr;
  std::size_t tls_bytes = 0;
  void* thread_struct = nullptr;
  std::size_t thread_bytes = 0;
  std::uintptr_t bionic_fs = 0;
};

// maybe_unused: armed by pthread_key_create only in the x86_64 path that also
// has the bionic struct offsets (`#elif !ACL_BIONIC_OFFSETS_AVAILABLE` selects
// a different attach), so a build without those offsets never references it.
// bionic's __pthread_internal_add and __pthread_internal_remove: the list of
// threads pthread_kill, pthread_gettid_np and pthread_getcpuclockid look a
// handle up in. Not exported; found in the staged libc's symbol table at
// bootstrap, and null where it has none (a stripped libc). bionic puts a thread
// on the list in pthread_create, and its startup puts the bootstrapping
// thread; a thread a4l attached was on no list, and a handle to one was
// "invalid pthread_t" there, which aborts: IL2CPP's collector signals every
// thread it knows of when it stops the world, and Gems of War's ended.
// Called on the thread's own bionic thread pointer: the list's lock is
// bionic's.
void (*g_bionic_thread_add)(void*) = nullptr;
void (*g_bionic_thread_remove)(void*) = nullptr;

void on_bionic_fs(std::uintptr_t bionic_fs, void (*fn)(void*), void* arg) {
  const std::uintptr_t glibc = tp_get();
  tp_set(bionic_fs);
  fn(arg);
  tp_set(glibc);
}

[[maybe_unused]] void release_attached_thread(void* p) {
  auto* a = static_cast<AttachedThread*>(p);
  // Off bionic's thread list before the struct it links is unmapped.
  if (g_bionic_thread_remove != nullptr && a->thread_struct != nullptr &&
      a->bionic_fs != 0)
    on_bionic_fs(a->bionic_fs, g_bionic_thread_remove, a->thread_struct);
  // Order matters: drop the pairing first, so no up-call can be routed to a TCB
  // that is about to be unmapped — and so a later mmap reusing the address
  // cannot collide with a stale entry.
  unregister_fs_pair(a->bionic_fs);
  t_bionic_fs = 0;  // a native reaching this thread again would now attach
                    // afresh, not use freed memory
  if (a->tls_block != nullptr)
    ::munmap(a->tls_block, a->tls_bytes);
  if (a->thread_struct != nullptr)
    ::munmap(a->thread_struct, a->thread_bytes);
  delete a;
}

// maybe_unused: paired with release_attached_thread above, same guard.
[[maybe_unused]] pthread_key_t g_attached_key;
[[maybe_unused]] std::once_flag g_attached_key_once;

// The DTV every attached thread starts with: all-zero, so its generation is
// kTlsGenerationNone. That makes the first dynamic-TLS access build the
// thread's real DTV, and stops
// __free_dynamic_tls's chain-walk here rather than passing a4l's memory to
// bionic's allocator. One process-wide instance, exactly as bionic's own
// `static const TlsDtv zero_dtv`. Bytes, not a struct: the layout belongs to
// bionic, and its size is measured, not assumed.
#if ACL_BIONIC_OFFSETS_AVAILABLE
alignas(16) char g_zero_dtv[ACL_BIONIC_SIZEOF_TLSDTV] = {};
#endif

}  // namespace

// The host's zone changed while the app runs. Nothing to do when TZ was not
// passed (the linker not yet bootstrapped takes it from this process's
// environment, which a4l updates as well). A localtime call that overlaps the
// write can read a mix of the two names: the bound above keeps it inside the
// buffer, that one call gets GMT, and the next reloads.
void set_bionic_tz(const std::string& zone) {
  if (!g_tz_placed.load() || zone.empty() ||
      zone.size() + 4 > sizeof(g_tz_env) - 1)
    return;
  char next[sizeof(g_tz_env)] = {};
  std::snprintf(next, sizeof(next), "TZ=%s", zone.c_str());
  for (std::size_t i = 0; i + 1 < sizeof(g_tz_env); ++i)
    __atomic_store_n(&g_tz_env[i], next[i], __ATOMIC_RELAXED);
}

#if defined(__aarch64__) && ACL_BIONIC_OFFSETS_AVAILABLE
// Defined with the arm64 down-call, further down; set where the thread-local
// it measures is first seen.
extern "C" __attribute__((visibility("hidden"))) std::int64_t acl_ndk_tls_disp;
#endif

#endif  // x86_64 || aarch64
#if !defined(__x86_64__) && !defined(__aarch64__)
void set_bionic_tz(const std::string&) {}  // no bionic runtime here
#endif

#if defined(__x86_64__) || defined(__aarch64__)

// The x86_64 bootstrap. Kept in an anonymous namespace so nothing here is
// inlined into callers compiled with a stack protector.
namespace {

#if defined(__x86_64__)
constexpr std::size_t kPage = 4096;  // the down-call trampolines' page
#endif

// ── Per-thread bionic thread pointer
// ───────────────────────────────────────────────────────── A bionic TCB
// belongs to ONE thread (it holds errno, pthread_self, pthread TLS, the DTV),
// so a thread running bionic code needs its own — see
// BionicRuntime::attach_current_thread. This slot holds the calling thread's
// bionic TCB, or 0 when the thread has never been attached. The down-call
// trampoline reads it *before* swapping (i.e. still on the caller's glibc %fs)
// via a constant %fs-relative displacement — hence initial-exec, which
// guarantees the slot lives in the static TLS block at a fixed offset from the
// thread pointer for EVERY thread. (Local-exec would do as well here;
// initial-exec states the requirement explicitly and survives this TU moving
// into a shared library.)
std::int64_t g_tls_disp =
    0;  // &t_bionic_fs - glibc %fs base; constant across threads

// Entered under bionic %fs (from the bionic .so); restore glibc for the real
// call, then bionic. Sets the *constant* glibc/bionic %fs (not a save/restore),
// which composes correctly under JNI re-entrancy with the down-call RunScope
// (up-calls always originate in bionic, down-calls in glibc). ── Releasing an
// attached thread ─────────────────────────────────────────────────────────────
// An attached thread must give its TCB back when it exits, or a process with
// any thread churn (ART's pools) grows without bound. Bionic cannot tell us:
// this thread was never one of its own, so it will not run bionic's thread-exit
// path, and __libc_register_thread_exit_callback only fires for threads bionic
// created. glibc can: a pthread key destructor runs ON the exiting thread,
// which is exactly where its bionic TCB has to be dismantled.
//
// What this CANNOT free — bionic's own per-thread dynamic-TLS blocks. If the
// thread's native code touched a dlopen'ed module's __thread variable, bionic's
// allocator has blocks hanging off the DTV, and __free_dynamic_tls (the only
// thing that knows how to release them) is __LIBC_HIDDEN__. See
// docs/ndk-scope.md.

std::uintptr_t get_fs() {
  return tp_get();
}
void set_fs(std::uintptr_t v) {
  tp_set(v);
}

// ── Signal %fs shim
// ────────────────────────────────────────────────────────────────────────── A
// thread running a bionic .so's native code holds the bionic %fs. If a signal
// lands then — ART's own thread-management signals (suspend/checkpoint), or a
// genuine fault — the glibc signal handler ART installs (libsigchain) runs with
// the WRONG %fs and crashes on its first glibc TLS access
// (pthread_getspecific). Interpose the KERNEL handler (raw rt_sigaction, below
// libsigchain's own sigaction interposition): restore this thread's glibc %fs
// via the pairing BEFORE delegating to ART's handler, then restore bionic on
// return. If ART's handler services the signal it returns and the thread
// resumes native code; if it's a real crash, ART now produces its proper report
// instead of the pthread_getspecific double-fault. Signals under glibc %fs (the
// normal case) pass straight through (glibc_fs_for returns 0). All of this is
// TLS-free until the swap, which the whole TU's -fno-stack-protector allows.
struct KSigaction {  // the KERNEL's layout (differs from glibc's: field order +
                     // 8-byte mask)
  void* handler = nullptr;           // sa_handler / sa_sigaction
  unsigned long flags = 0;           // sa_flags (SA_RESTORER, SA_SIGINFO, …)
  void (*restorer)(void) = nullptr;  // sa_restorer — required on x86_64
  unsigned long mask = 0;            // sa_mask (first 64 signals)
};
int raw_rt_sigaction(int sig, const KSigaction* act, KSigaction* old) {
  return static_cast<int>(
      syscall(SYS_rt_sigaction, sig, act, old, sizeof(unsigned long)));
}
struct SavedSig {
  void* handler = nullptr;
  unsigned long flags = 0;
};
SavedSig g_saved_sig[65];  // indexed by signo (1..64)
std::atomic<bool> g_shims_installed{false};

// True if `fs` is a glibc thread pointer (TCB) and not a bionic one,
// signal-safe: the layouts are in ndk/thread_pointer.h. It tells an ART/glibc
// thread — whose %fs ART's own fault handler must use (Thread::Current() lives
// in it) — from a bionic-spawned thread ART never owned. This is the correct
// generalization of is_known_glibc_fs(): it recognizes EVERY glibc thread,
// including ART's own worker/JIT/app (e.g. Telegram DispatchQueue) threads
// that never attached across the bionic boundary and so are absent from the
// pairing table. `fs` is the live TCB of the faulting thread, so the loads are
// always mapped — no fault, no allocation.
//
// The test was x86-64's alone, and false for every thread on AArch64. There a
// Java null dereference on an ART thread, once an app library was loaded, was
// handed to ART under the null-ART thread pointer below: ART declined its own
// null check and the process died of SIGSEGV.
bool is_glibc_fs(std::uintptr_t fs) {
  return is_glibc_thread_pointer(fs);
}

// A glibc %fs whose libart Thread::self_tls_ reads null, donated by a real
// glibc thread that parks forever and never attaches to ART. A signal delivered
// to a bionic-spawned engine thread (one ART does not own — Flutter/Skia/Dart
// spawn ~18) runs ART's chained fault handler; without a valid glibc %fs it
// dereferences a garbage Thread and SEGV_ACCERRs, and ART's all-thread crash
// dump (rt_tgsigqueueinfo) cascades the same fault onto every such thread.
// Under this %fs, Thread::Current() is null, so ART's
// FaultManager::IsInGeneratedCode returns false and HandleFault declines
// cleanly instead of crashing. See docs/ndk-scope.md.
std::atomic<std::uintptr_t> g_null_art_fs{0};
void* null_art_fs_donor(void*) {
  g_null_art_fs.store(
      get_fs(),
      std::memory_order_release);  // this thread's glibc %fs; self_tls_ == null
  for (;;)
    pause();  // park forever: the %fs must outlive the process, and the thread
              // must never run ART
  return nullptr;
}
void ensure_null_art_fs() {
  if (g_null_art_fs.load(std::memory_order_acquire) != 0)
    return;
  pthread_t t;
  if (pthread_create(&t, nullptr, null_art_fs_donor, nullptr) != 0)
    return;
  pthread_detach(t);
  for (int i = 0;
       i < 10000 && g_null_art_fs.load(std::memory_order_acquire) == 0; ++i)
    usleep(100);  // wait for the donor to publish its %fs before any signal can
                  // need it
}

// --- Phase 2: bionic->host-Mesa GL forwarding
// ------------------------------------------------- Flutter/Impeller renders GL
// on bionic-spawned engine threads, but host Mesa (glibc libglvnd) keeps the
// current context in per-thread TLS (_glapi_tls_Current). The generated bionic
// libEGL.so / libGLESv2.so (acl_egl_fwd.c / acl_gles_fwd.c) are thin
// trampolines: each entrypoint reads the bridge below, wrfsbase's to a *glibc*
// %fs that is Mesa's TLS home, calls the host Mesa symbol, and swaps back. The
// bridge is { donor_fs; fns[] } — populated here and its address written into
// the forwarder libs' acl_gl_{egl,gles}_bridge globals after they load. See
// docs/ndk-scope.md.
#include "gl_forward_syms.inc"  // kEglForwardSyms[], kGlesForwardSyms[] — ABI-ordered (see the .inc)
constexpr int kEglSymCount =
    static_cast<int>(sizeof(kEglForwardSyms) / sizeof(kEglForwardSyms[0]));
constexpr int kGlesSymCount =
    static_cast<int>(sizeof(kGlesForwardSyms) / sizeof(kGlesForwardSyms[0]));
struct GlBridge {
  std::uintptr_t donor_fs;  // offset 0: the donor glibc %fs (Mesa's per-thread
                            // TLS lives here)
  // offset 8: host-Mesa function pointers, indexed to match the forwarders.
  // Sized with headroom over the current symbol counts so adding entries to
  // gl-forwarders.py does not silently overflow.
  void* fns[512];
};
static_assert(kEglSymCount <= 512 && kGlesSymCount <= 512,
              "GlBridge::fns too small for symbol table");

// A POOL of parked glibc threads whose %fs the app's GL threads borrow (one
// donor per GL thread), so host Mesa's per-thread state (current context,
// driver TLS) is never shared between two GL threads. Flutter drives GL from a
// raster thread AND an IO thread; sharing one donor makes Mesa treat them as
// one and write through stale per-thread pointers, corrupting memory. Each
// donor publishes its %fs then parks forever. Created AFTER host Mesa is
// dlopen'd, so Mesa's initial-exec _glapi_tls_Current lands in each donor's
// static TLS. The forwarders map caller-thread -> donor via acl_gl_pick_donor
// (in libEGL.so); a4l only fills the pool here.
constexpr int kGlDonorPool = 8;
std::atomic<std::uintptr_t> g_gl_donor_pool[kGlDonorPool];
std::atomic<int> g_gl_donor_published{0};
void* g_gl_pick_donor =
    nullptr;  // address of libEGL.so's acl_gl_pick_donor, for the JIT stubs
// libEGL.so's acl_gl_donor_map: {bionic thread pointer, donor} pairs, the
// thread each GL donor is lent to.
const std::uintptr_t* g_gl_donor_map = nullptr;
// a4l's own display, handed to the app for eglGetDisplay
// (acl_native_egl_get_display): a4l draws on it, so no eglTerminate of the
// app's takes it down.
std::atomic<void*> g_acl_egl_display{nullptr};
#if defined(__aarch64__)
// libEGL.so's acl_gl_call_x15: calls the function in x15 on the calling
// thread's donor thread pointer. The arm64 JIT stubs end there.
void* g_gl_call_x15 = nullptr;
#endif
// Registry of glibc %fs values whose GL is donor-routed (a producer/native-GL
// context is current on that thread). Set by the Java eglMakeCurrent path; read
// by GLUtils so its texImage2D routes to the same donor. Defined here (visible
// to the routing helpers below the anon namespace).
std::uintptr_t g_gl_route[64] = {0};
std::mutex g_gl_route_mu;
void* gl_fs_donor(void* arg) {
  const int i = static_cast<int>(reinterpret_cast<intptr_t>(arg));
  g_gl_donor_pool[i].store(get_fs(), std::memory_order_release);
  g_gl_donor_published.fetch_add(1, std::memory_order_release);
  for (;;)
    pause();  // park forever: this %fs must outlive the process; the thread
              // never runs itself
  return nullptr;
}
void ensure_gl_donor_pool() {
  static std::atomic<bool> done{false};
  if (done.exchange(true))
    return;
  for (int i = 0; i < kGlDonorPool; ++i) {
    pthread_t t;
    if (pthread_create(&t, nullptr, gl_fs_donor,
                       reinterpret_cast<void*>(intptr_t(i))) == 0)
      pthread_detach(t);
  }
  for (int k = 0; k < 20000 && g_gl_donor_published.load(
                                   std::memory_order_acquire) < kGlDonorPool;
       ++k)
    usleep(100);  // wait for every donor to publish its %fs before any GL call
                  // can need one
}

// Attach-donor pool: parked glibc threads whose %fs a bionic-spawned thread
// borrows to host its ART Thread when it calls AttachCurrentThread (the reverse
// of attach_current_thread, which gives a glibc thread a bionic TCB). ART keeps
// per-thread state -- Thread::Current, the JNIEnv -- in this %fs's glibc TLS,
// so a real AttachCurrentThreadInternal can run instead of SEGV'ing under
// bionic %fs. One donor per attaching thread (never shared: two threads sharing
// one %fs would overwrite each other's Thread), assigned once and kept for the
// thread's life. Same parked-forever pattern as the GL donors. Known
// limitation: ART reads this thread's stack bounds from the DONOR's pthread,
// not the bionic thread's -- fine for short JNI up-calls; a GC that scans the
// stack mid-call could miss roots. Chromium's single-process WebView keeps many
// threads attached at once (ThreadPool workers + GPU/ Viz/IO/compositor) and
// churns them over a session, so the pool is sized for peak CONCURRENCY (not
// total) and a slot is RECLAIMED when its thread detaches
// (release_attach_donor_by_fs, called from w_DetachCurrentThread). A monotonic
// pool of 16 exhausted mid-run: w_AttachCurrentThread then returned JNI_ERR and
// Chromium's CHECK_EQ(JNI_OK, ret) aborted (SIGTRAP -> ART's fault handler
// reenters -> hang), intermittently at startup or later. See docs/ndk-scope.md.
constexpr int kAttachDonorPool = 64;
std::atomic<std::uintptr_t> g_attach_donor_pool[kAttachDonorPool];
std::atomic<bool>
    g_attach_donor_claimed[kAttachDonorPool];  // false = free; reclaimed on
                                               // detach
std::atomic<int> g_attach_donor_published{0};
void* attach_fs_donor(void* arg) {
  const int i = static_cast<int>(reinterpret_cast<intptr_t>(arg));
  g_attach_donor_pool[i].store(get_fs(), std::memory_order_release);
  g_attach_donor_published.fetch_add(1, std::memory_order_release);
  for (;;)
    pause();  // park forever: this %fs must outlive the process; the thread
              // never runs ART
  return nullptr;
}
void ensure_attach_donor_pool() {
  static std::atomic<bool> done{false};
  if (done.exchange(true))
    return;
  pthread_attr_t attr;
  const bool have_attr = pthread_attr_init(&attr) == 0;
  if (have_attr)
    pthread_attr_setstacksize(
        &attr, 1u << 20);  // 1 MiB: donor only parks; bound VMA at 64x
  for (int i = 0; i < kAttachDonorPool; ++i) {
    pthread_t t;
    if (pthread_create(&t, have_attr ? &attr : nullptr, attach_fs_donor,
                       reinterpret_cast<void*>(intptr_t(i))) == 0)
      pthread_detach(t);
  }
  if (have_attr)
    pthread_attr_destroy(&attr);
  for (int k = 0;
       k < 20000 && g_attach_donor_published.load(std::memory_order_acquire) <
                        kAttachDonorPool;
       ++k)
    usleep(100);
}
// Claim a free donor slot (reclaimed after detach), or -1 if all published
// donors are in use.
int claim_attach_donor() {
  const int pub = g_attach_donor_published.load(std::memory_order_acquire);
  for (int i = 0; i < pub && i < kAttachDonorPool; ++i) {
    bool expected = false;
    if (g_attach_donor_claimed[i].compare_exchange_strong(
            expected, true, std::memory_order_acq_rel))
      return i;
  }
  return -1;
}

// A borrowing bionic thread's REAL stack, recorded per donor slot so the
// interposed pthread_getattr_np (below) can report it to ART. Without this, ART
// reads the DONOR's (tiny, parked) stack via pthread_getattr_np and its GC /
// stack-overflow logic scans the wrong range.
struct BorrowerStack {
  std::atomic<std::uintptr_t> donor_fs{0};  // published last; 0 = slot unused
  std::uintptr_t low = 0;
  std::uintptr_t size = 0;
};
BorrowerStack g_borrower_stacks[kAttachDonorPool];

// Reclaim the donor whose published %fs is `glibc_fs` when its borrowing thread
// detaches, so a later attach can reuse the slot (bounds the pool by peak
// concurrency, not total attaches). TLS-free (atomics only) — safe to call
// under bionic %fs from w_DetachCurrentThread.
void release_attach_donor_by_fs(std::uintptr_t glibc_fs) {
  const int pub = g_attach_donor_published.load(std::memory_order_acquire);
  for (int i = 0; i < pub && i < kAttachDonorPool; ++i) {
    if (g_attach_donor_pool[i].load(std::memory_order_acquire) == glibc_fs) {
      g_borrower_stacks[i].donor_fs.store(
          0, std::memory_order_release);  // stack no longer borrowed
      g_attach_donor_claimed[i].store(
          false, std::memory_order_release);  // publish last: slot now free
      return;
    }
  }
}

static bool is_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}
static unsigned hexv(char c) {
  return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
}

// Where a /proc/self/maps line's name starts: past the address range and the
// four fields after it. An unnamed mapping's is the end of the line.
const char* maps_line_name(const char* p) {
  for (int field = 0; field < 5; ++field) {
    while (*p != '\0' && *p != ' ')
      ++p;
    while (*p == ' ')
      ++p;
  }
  return p;
}

// What ART closes at the low end of a stack it attaches a thread on: its
// kStackOverflowProtectedSize.
constexpr std::uintptr_t kArtProtectedBytes = 4096;

// TLS-free (raw syscalls, no malloc/stdio): find the /proc/self/maps region
// containing `sp` -- the calling thread's stack. Runs under bionic %fs at
// pairing time, so it must touch no glibc TLS.
//
// *out_closed_below says whether the mapping directly under that region has no
// access and carries the region's own name: a part of this stack that was
// closed, which is what ART leaves of an earlier attach. The guard a bionic
// stack is made with has no name where the stack has one, and is not counted.
// On a kernel that names no mappings the two cannot be told apart, and either
// counts.
bool stack_region_for(std::uintptr_t sp,
                      std::uintptr_t* out_low,
                      std::uintptr_t* out_high,
                      bool* out_closed_below) {
  const long fd = syscall(SYS_openat, AT_FDCWD, "/proc/self/maps",
                          O_RDONLY | O_CLOEXEC, 0L);
  if (fd < 0)
    return false;
  char buf[8192];
  char line[512];
  std::size_t ll = 0;
  bool found = false;
  // The line before the one being read: where it ends, whether it has any
  // access, and the start of its name.
  constexpr std::size_t kName = 48;
  std::uintptr_t prev_end = 0;
  bool prev_closed = false;
  char prev_name[kName] = {};
  for (;;) {
    const long n = syscall(SYS_read, fd, buf, sizeof buf);
    if (n <= 0)
      break;
    for (long i = 0; i < n; ++i) {
      const char c = buf[i];
      if (c != '\n') {
        if (ll < sizeof line - 1)
          line[ll++] = c;
        continue;
      }
      line[ll] = '\0';
      ll = 0;
      const char* p = line;
      std::uintptr_t a = 0, b = 0;
      while (is_hex(*p))
        a = a * 16 + hexv(*p++);
      if (*p != '-')
        continue;
      ++p;
      while (is_hex(*p))
        b = b * 16 + hexv(*p++);
      const bool closed =
          p[0] == ' ' && p[1] == '-' && p[2] == '-' && p[3] == '-';
      const char* name = maps_line_name(line);
      if (a <= sp && sp < b) {
        *out_low = a;
        *out_high = b;
        bool same_name = true;
        for (std::size_t k = 0; k < kName - 1; ++k) {
          if (name[k] != prev_name[k]) {
            same_name = false;
            break;
          }
          if (name[k] == '\0')
            break;
        }
        *out_closed_below = prev_end == a && prev_closed && same_name;
        found = true;
        break;
      }
      prev_end = b;
      prev_closed = closed;
      std::size_t k = 0;
      for (; k < kName - 1 && name[k] != '\0'; ++k)
        prev_name[k] = name[k];
      prev_name[k] = '\0';
    }
    if (found)
      break;
  }
  syscall(SYS_close, fd);
  return found;
}

int acl_anw_one_size_tramp(void* window, int* w, int* h);

// The current thread's glibc %fs, pairing an unpaired bionic-spawned thread
// with an attach donor on demand so it can cross into a4l's glibc code (ART
// attach, or a pkg asset read). Once paired the thread keeps its donor for the
// process's life. Records the thread's real stack against the donor slot so
// pthread_getattr_np reports it. Returns 0 only when the donor pool is
// exhausted.
std::uintptr_t ensure_paired_glibc_fs() {
  const std::uintptr_t bionic_fs = get_fs();
  const std::uintptr_t glibc_fs = glibc_fs_for(bionic_fs);
  if (glibc_fs != 0)
    return glibc_fs;
  const int idx = claim_attach_donor();
  if (idx < 0)
    return 0;
  const std::uintptr_t donor =
      g_attach_donor_pool[idx].load(std::memory_order_acquire);
  std::uintptr_t low = 0, high = 0;
  bool closed_below = false;
  if (stack_region_for(
          reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)), &low,
          &high, &closed_below)) {
    // ART closes the lowest page of the stack it is told of, to catch a stack
    // overflow, and leaves it closed when the thread detaches. The region the
    // thread runs in then begins a page higher. Told of that region as it is,
    // ART closed the next page up at the next attach: a thread that attaches
    // for each call it makes into Java, as a library's callback thread does,
    // lost a page of its stack every time, and after some 250 attaches on a
    // 1 MiB stack ART refused it as too small or aborted on finding its stack
    // pointer below the stack. The page closed last time is counted back in,
    // so the thread is shown the same stack at every attach, as it is on
    // Android, and ART closes the page it closed before.
    if (closed_below && low >= kArtProtectedBytes)
      low -= kArtProtectedBytes;
    g_borrower_stacks[idx].low = low;
    g_borrower_stacks[idx].size = high - low;
    g_borrower_stacks[idx].donor_fs.store(
        donor, std::memory_order_release);  // publish last
  }
  register_fs_pair(bionic_fs, donor);
  return donor;
}

// eglGetProcAddress is special: the pointers it returns are called DIRECTLY by
// the app (Impeller resolves its whole GL proc table this way), bypassing the
// static forwarders — so they must be %fs-swapping trampolines too, or Mesa's
// libGLdispatch reads _glapi_tls_Current under the app's bionic %fs and faults.
// real Mesa eglGetProcAddress, captured at install time.
void* (*g_mesa_egl_gpa)(const char*) = nullptr;

// A bump-allocated executable page pool + a cache of Mesa-ptr -> JIT
// trampoline, so each proc is wrapped once. Guarded by a mutex
// (eglGetProcAddress can be called from several threads).
std::mutex g_gl_jit_mu;
std::unordered_map<void*, void*> g_gl_jit_cache;
uint8_t* g_gl_jit_page = nullptr;
size_t g_gl_jit_used = 0, g_gl_jit_cap = 0;

// Emit a trampoline that resolves THIS thread's donor %fs (acl_gl_pick_donor,
// which clobbers only rax/r10/r11 so the live args survive), wrfsbase's to it,
// calls `mesa`, and restores the bionic %fs. Same per-thread-donor shape as the
// static forwarders; cached by `mesa`.
void* gl_jit_wrap(void* mesa) {
  if (mesa == nullptr || g_gl_pick_donor == nullptr)
    return nullptr;
#if defined(__aarch64__)
  if (g_gl_call_x15 == nullptr)
    return nullptr;
#endif
  std::lock_guard<std::mutex> lk(g_gl_jit_mu);
  auto it = g_gl_jit_cache.find(mesa);
  if (it != g_gl_jit_cache.end())
    return it->second;

#if defined(__x86_64__)
  static constexpr size_t kStub =
      176;  // frame + 8-slot arg copy + swap/call/restore
#else
  static constexpr size_t kStub = 32;  // three instructions, two addresses
#endif
  if (g_gl_jit_page == nullptr || g_gl_jit_used + kStub > g_gl_jit_cap) {
    g_gl_jit_cap = 64 * 1024;
    g_gl_jit_page = static_cast<uint8_t*>(
        mmap(nullptr, g_gl_jit_cap, PROT_READ | PROT_WRITE | PROT_EXEC,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    g_gl_jit_used = 0;
    if (g_gl_jit_page == MAP_FAILED) {
      g_gl_jit_page = nullptr;
      return nullptr;
    }
  }
  uint8_t* p = g_gl_jit_page + g_gl_jit_used;
#if defined(__aarch64__)
  // The function to call goes in x15 and libEGL.so's acl_gl_call_x15 does the
  // rest, as it does for the static forwarders.
  const std::uint32_t insns[4] = {
      0x5800008F,  // ldr x15, .+16  (mesa)
      0x580000B0,  // ldr x16, .+20  (acl_gl_call_x15)
      0xD61F0200,  // br  x16
      0xD503201F,  // nop
  };
  const std::uintptr_t words[2] = {
      reinterpret_cast<std::uintptr_t>(mesa),
      reinterpret_cast<std::uintptr_t>(g_gl_call_x15)};
  std::memcpy(p, insns, sizeof(insns));
  std::memcpy(p + sizeof(insns), words, sizeof(words));
  __builtin___clear_cache(reinterpret_cast<char*>(p),
                          reinterpret_cast<char*>(p + kStub));
#else
  size_t n = 0;
  auto b = [&](std::initializer_list<uint8_t> bytes) {
    for (uint8_t x : bytes)
      p[n++] = x;
  };
  auto imm64 = [&](std::uintptr_t v) {
    for (int i = 0; i < 8; ++i)
      p[n++] = uint8_t(v >> (8 * i));
  };
  auto imm32 = [&](int32_t v) {
    for (int i = 0; i < 4; ++i)
      p[n++] = uint8_t(uint32_t(v) >> (8 * i));
  };
  // Same frame + stack-arg copy as the static forwarders (see
  // gen-gl-forwarders.py): a bare push would shift a GL entry's stack-passed
  // args and make Mesa read the saved %fs as an arg pointer.
  b({0x55});              // push %rbp
  b({0x48, 0x89, 0xE5});  // mov %rsp,%rbp   ([rbp+16+8k] = app stack args)
  b({0x49, 0xBB});
  imm64(reinterpret_cast<std::uintptr_t>(
      g_gl_pick_donor));  // movabs pick_donor,%r11
  b({0x41, 0xFF,
     0xD3});  // call *%r11      (rax = this thread's donor; args live)
  b({0xF3, 0x49, 0x0F, 0xAE, 0xC3});  // rdfsbase %r11   (caller bionic %fs)
  b({0x49, 0x89, 0xC2});              // mov %rax,%r10   (donor)
  b({0x41, 0x53});                    // push %r11       ([rbp-8]  = bionic %fs)
  b({0x41, 0x52});                    // push %r10       ([rbp-16] = donor)
  for (int k = 7; k >= 0; --k) {      // copy 8 stack slots (slot7..slot0)
    b({0x48, 0x8B, 0x85});
    imm32(16 + 8 * k);  // mov 0x10+8k(%rbp),%rax
    b({0x50});          // push %rax
  }
  b({0xF3, 0x49, 0x0F, 0xAE, 0xD2});  // wrfsbase %r10   (%fs = donor)
  b({0x49, 0xBA});
  imm64(reinterpret_cast<std::uintptr_t>(mesa));  // movabs mesa, %r10
  b({0x41, 0xFF, 0xD2});  // call *%r10      (Mesa; copied stack args in place)
  b({0x4C, 0x8B, 0x5D, 0xF8});        // mov -8(%rbp),%r11  (caller bionic %fs)
  b({0xF3, 0x49, 0x0F, 0xAE, 0xD3});  // wrfsbase %r11   (%fs = bionic)
  b({0x48, 0x89, 0xEC});              // mov %rbp,%rsp
  b({0x5D});                          // pop %rbp
  b({0xC3});                          // ret
#endif
  g_gl_jit_used += kStub;
  g_gl_jit_cache.emplace(mesa, p);
  return p;
}

// eglSwapBuffersWithDamageKHR and ...EXT, one function in Mesa, which an app
// gets by name. A surface whose swap a4l makes itself is swapped whole: the
// damage is a hint. Mesa's own would not give such a frame to anyone.
std::atomic<unsigned (*)(void*, void*, const int*, int)> g_mesa_swap_damage{
    nullptr};
unsigned acl_egl_swap_buffers_with_damage(void* dpy,
                                          void* surface,
                                          const int* rects,
                                          int n);

// Replacement for eglGetProcAddress installed into the EGL bridge slot: resolve
// `name` in host Mesa, then hand back a %fs-swapping trampoline instead of the
// raw dispatch pointer. Runs under the donor %fs (the forwarder swapped before
// calling this), so calling Mesa here is safe. The external-texture import
// shims (defined after g_native_gl_hooks, which they read). Host Mesa has
// neither entry point, so acl_egl_get_proc_address hands these back — wrapped
// like any Mesa ptr so they run under a donor %fs — for the engine's
// Texture/ImageExternalTexture path.
void* acl_egl_get_native_client_buffer_android(void* ahb);
void* acl_egl_create_image_khr(void* dpy,
                               void* ctx,
                               unsigned target,
                               void* buffer,
                               const int* attribs);

// EGL_ANDROID_presentation_time. Desktop Mesa has no such entry point, and an
// app that resolves it by name got null: the frame pacer Unity builds in
// (Swappy) took that as no EGL at all, left its EGL wrapper null, and its swap
// called through it. libEGL.so exports the same no-op for an app that links
// it. EGL_TRUE: the time is a hint, and a4l presents each frame when it is
// swapped.
unsigned acl_egl_presentation_time_android(void* dpy, void* sur, long long t) {
  (void)dpy;
  (void)sur;
  (void)t;
  return 1u;
}

// EGL_KHR_debug. The callback an app gives eglDebugMessageControlKHR is its
// own code, and Mesa calls it on whichever thread an EGL call failed on, under
// the GL donor thread pointer that call was made on. Handed to Mesa as it is,
// it ran on glibc's thread pointer: Chromium's WebView registers one, Zoom's
// own GL library made an EGL call that failed, and Chromium's callback faulted
// in bionic's pthread_getspecific. Mesa is given a4l's callback instead, which
// finds the bionic thread the donor is lent to, calls the app's on it, and
// comes back. A message on a thread with no bionic side is dropped: there is
// no thread pointer to run the app's code under. glDebugMessageCallback, GL's
// own, is below.
using EglDebugProc = void (*)(unsigned error,
                              const char* command,
                              int type,
                              void* thread_label,
                              void* object_label,
                              const char* message);
std::atomic<EglDebugProc> g_app_egl_debug{nullptr};
int (*g_mesa_egl_debug_control)(EglDebugProc, const std::intptr_t*) = nullptr;
unsigned (*g_mesa_egl_query_debug)(int, std::intptr_t*) = nullptr;
constexpr int kEglDebugCallbackKhr = 0x33B8;  // EGL_DEBUG_CALLBACK_KHR

// The bionic thread pointer the GL donor `donor` is lent to, or 0.
std::uintptr_t bionic_fs_for_gl_donor(std::uintptr_t donor) {
  if (g_gl_donor_map == nullptr || donor == 0)
    return 0;
  for (int i = 0; i < kGlDonorPool; ++i) {
    const std::uintptr_t b =
        __atomic_load_n(&g_gl_donor_map[2 * i], __ATOMIC_ACQUIRE);
    const std::uintptr_t d =
        __atomic_load_n(&g_gl_donor_map[2 * i + 1], __ATOMIC_ACQUIRE);
    if (b != 0 && d == donor)
      return b;
  }
  return 0;
}

// Mesa's callback, on the donor. Nothing between the two set_fs calls touches
// glibc's thread-local storage.
void acl_egl_debug_callback(unsigned error,
                            const char* command,
                            int type,
                            void* thread_label,
                            void* object_label,
                            const char* message) {
  const EglDebugProc app = g_app_egl_debug.load(std::memory_order_acquire);
  if (app == nullptr)
    return;
  const std::uintptr_t donor = get_fs();
  const std::uintptr_t bionic = bionic_fs_for_gl_donor(donor);
  if (bionic == 0)
    return;
  set_fs(bionic);
  app(error, command, type, thread_label, object_label, message);
  set_fs(donor);
}

// The app's eglDebugMessageControlKHR, reached through a JIT stub, so on the
// donor thread pointer.
int acl_egl_debug_message_control_khr(EglDebugProc callback,
                                      const std::intptr_t* attribs) {
  g_app_egl_debug.store(callback, std::memory_order_release);
  return g_mesa_egl_debug_control(
      callback != nullptr ? &acl_egl_debug_callback : nullptr, attribs);
}

// glDebugMessageCallback, which the forwarders leave out
// (tools/gen-gl-forwarders.py) and an app gets by name. GL keeps a callback for
// each context, so the app's callback and its argument go to Mesa as the
// argument of a4l's own. Each pair is kept for the life of the process: a
// context may call it until the context is gone, and an app has a few.
using GlDebugProc = void (*)(unsigned source,
                             unsigned type,
                             unsigned id,
                             unsigned severity,
                             int length,
                             const char* message,
                             const void* user);
using GlDebugCallback = void (*)(GlDebugProc, const void*);
std::atomic<GlDebugCallback> g_mesa_gl_debug_callback{nullptr};
using AppGlDebug = std::pair<GlDebugProc, const void*>;

// Mesa's callback, as acl_egl_debug_callback above.
void acl_gl_debug_callback(unsigned source,
                           unsigned type,
                           unsigned id,
                           unsigned severity,
                           int length,
                           const char* message,
                           const void* user) {
  const auto* app = static_cast<const AppGlDebug*>(user);
  const std::uintptr_t donor = get_fs();
  const std::uintptr_t bionic = bionic_fs_for_gl_donor(donor);
  if (app == nullptr || bionic == 0)
    return;
  set_fs(bionic);
  app->first(source, type, id, severity, length, message, app->second);
  set_fs(donor);
}

void acl_gl_debug_message_callback(GlDebugProc callback, const void* user) {
  const GlDebugCallback mesa =
      g_mesa_gl_debug_callback.load(std::memory_order_acquire);
  if (callback == nullptr) {
    mesa(nullptr, nullptr);
    return;
  }
  static std::mutex mu;
  static std::set<AppGlDebug> pairs;  // a set's elements do not move
  const AppGlDebug* app = nullptr;
  {
    std::lock_guard<std::mutex> lk(mu);
    app = &*pairs.emplace(callback, user).first;
  }
  mesa(&acl_gl_debug_callback, app);
}

// eglSetBlobCacheFuncsANDROID: the app's store of compiled shaders, which Mesa
// calls while it compiles. Called as the debug callbacks are, and on a thread
// with no bionic side (one of Mesa's own) not at all: nothing is stored, or
// nothing found. The functions get no argument of the app's, and EGL takes
// them once for a display, so the first pair is kept.
using BlobSet = void (*)(const void* key, long ksize, const void* v, long n);
using BlobGet = long (*)(const void* key, long ksize, void* v, long n);
std::atomic<BlobSet> g_app_blob_set{nullptr};
std::atomic<BlobGet> g_app_blob_get{nullptr};
void (*g_mesa_egl_set_blob_cache)(void*, BlobSet, BlobGet) = nullptr;

void acl_egl_blob_set(const void* key, long ksize, const void* v, long n) {
  const std::uintptr_t donor = get_fs();
  const std::uintptr_t bionic = bionic_fs_for_gl_donor(donor);
  const BlobSet app = g_app_blob_set.load(std::memory_order_acquire);
  if (app == nullptr || bionic == 0)
    return;
  set_fs(bionic);
  app(key, ksize, v, n);
  set_fs(donor);
}

long acl_egl_blob_get(const void* key, long ksize, void* v, long n) {
  const std::uintptr_t donor = get_fs();
  const std::uintptr_t bionic = bionic_fs_for_gl_donor(donor);
  const BlobGet app = g_app_blob_get.load(std::memory_order_acquire);
  if (app == nullptr || bionic == 0)
    return 0;
  set_fs(bionic);
  const long size = app(key, ksize, v, n);
  set_fs(donor);
  return size;
}

void acl_egl_set_blob_cache_funcs(void* dpy, BlobSet set, BlobGet get) {
  if (set != nullptr && get != nullptr) {
    BlobSet none = nullptr;
    if (g_app_blob_set.compare_exchange_strong(none, set))
      g_app_blob_get.store(get, std::memory_order_release);
  }
  g_mesa_egl_set_blob_cache(dpy, set != nullptr ? &acl_egl_blob_set : nullptr,
                            get != nullptr ? &acl_egl_blob_get : nullptr);
}

// eglQueryDebugKHR: the app asking for its callback is given its own.
unsigned acl_egl_query_debug_khr(int attribute, std::intptr_t* value) {
  if (attribute == kEglDebugCallbackKhr && value != nullptr) {
    *value = reinterpret_cast<std::intptr_t>(
        g_app_egl_debug.load(std::memory_order_acquire));
    return 1;  // EGL_TRUE
  }
  return g_mesa_egl_query_debug(attribute, value);
}

// eglInitialize and eglTerminate, counted per display as Android's EGL counts
// them: a display is terminated in Mesa only when the last of those who
// initialized it lets go. Mesa has one EGLDisplay for a native display in the
// process, and its eglTerminate takes it from everyone: Zoom's own GL library,
// done, terminated the display Chromium's WebView was drawing with, and every
// context the WebView asked for after was refused (EGL_NOT_INITIALIZED); its
// pages were white. a4l's own display is never terminated by the app.
int (*g_mesa_egl_initialize)(void*, int*, int*) = nullptr;
int (*g_mesa_egl_terminate)(void*) = nullptr;
std::mutex g_egl_display_users_mu;
std::unordered_map<void*, int> g_egl_display_users;

int acl_egl_initialize(void* dpy, int* major, int* minor) {
  const int ok = g_mesa_egl_initialize(dpy, major, minor);
  if (ok != 0) {
    std::lock_guard<std::mutex> lk(g_egl_display_users_mu);
    ++g_egl_display_users[dpy];
  }
  return ok;
}

int acl_egl_terminate(void* dpy) {
  int left = 0;
  {
    std::lock_guard<std::mutex> lk(g_egl_display_users_mu);
    auto it = g_egl_display_users.find(dpy);
    if (it != g_egl_display_users.end()) {
      left = --it->second;
      if (left <= 0)
        g_egl_display_users.erase(it);
    }
  }
  if (left > 0) {
    log::i(kTag, "eglTerminate({}): {} user(s) of the display left; kept", dpy,
           left);
    return 1;  // EGL_TRUE
  }
  if (dpy == g_acl_egl_display.load(std::memory_order_acquire)) {
    log::i(kTag, "eglTerminate({}): a4l's own display; kept", dpy);
    return 1;
  }
  return g_mesa_egl_terminate(dpy);
}

// eglCreateContext, through the bridge: Mesa's, and on a refusal the
// attributes asked for and Mesa's error, which the app cannot read back if it
// makes another EGL call first (Chromium logs "failed with error EGL_SUCCESS").
// The first refusals are logged in full; after that, a count every 1000.
void* (*g_mesa_egl_create_context)(void*, void*, void*, const int*) = nullptr;
int (*g_mesa_egl_get_error)() = nullptr;
std::atomic<int> g_egl_context_refusals{0};

void* acl_egl_create_context(void* dpy,
                             void* config,
                             void* share,
                             const int* attribs) {
  void* ctx = g_mesa_egl_create_context(dpy, config, share, attribs);
  if (ctx != nullptr)
    return ctx;
  const int n = g_egl_context_refusals.fetch_add(1) + 1;
  if (n > 8 && n % 1000 != 0)
    return ctx;
  const int error =
      g_mesa_egl_get_error != nullptr ? g_mesa_egl_get_error() : 0;
  std::string list;
  for (int i = 0;
       attribs != nullptr && attribs[i] != 0x3038 /* EGL_NONE */ && i < 64;
       i += 2)
    list += fmt::format(" 0x{:x}=0x{:x}", attribs[i], attribs[i + 1]);
  log::w(kTag,
         "eglCreateContext refused ({} so far): error 0x{:x}, config {}, share "
         "{}, attributes:{}",
         n, error, config, share, list.empty() ? " none" : list);
  return ctx;
}

void* const* g_egl_bridge_fns = nullptr;  // libEGL.so's table, once filled

void* acl_egl_get_proc_address(const char* name) {
  if (g_mesa_egl_gpa == nullptr || name == nullptr)
    return nullptr;
  if (std::strcmp(name, "eglDebugMessageControlKHR") == 0) {
    g_mesa_egl_debug_control =
        reinterpret_cast<decltype(g_mesa_egl_debug_control)>(
            g_mesa_egl_gpa(name));
    return g_mesa_egl_debug_control == nullptr
               ? nullptr
               : gl_jit_wrap(reinterpret_cast<void*>(
                     &acl_egl_debug_message_control_khr));
  }
  // The same counting for an app that resolves these by name.
  if (std::strcmp(name, "eglInitialize") == 0 && g_mesa_egl_initialize)
    return gl_jit_wrap(reinterpret_cast<void*>(&acl_egl_initialize));
  if (std::strcmp(name, "eglTerminate") == 0 && g_mesa_egl_terminate)
    return gl_jit_wrap(reinterpret_cast<void*>(&acl_egl_terminate));
  if (std::strcmp(name, "eglQueryDebugKHR") == 0) {
    g_mesa_egl_query_debug = reinterpret_cast<decltype(g_mesa_egl_query_debug)>(
        g_mesa_egl_gpa(name));
    return g_mesa_egl_query_debug == nullptr
               ? nullptr
               : gl_jit_wrap(reinterpret_cast<void*>(&acl_egl_query_debug_khr));
  }
  if (std::strcmp(name, "eglSwapBuffersWithDamageKHR") == 0 ||
      std::strcmp(name, "eglSwapBuffersWithDamageEXT") == 0) {
    auto real = reinterpret_cast<unsigned (*)(void*, void*, const int*, int)>(
        g_mesa_egl_gpa(name));
    if (real == nullptr)
      return nullptr;
    g_mesa_swap_damage.store(real, std::memory_order_release);
    return gl_jit_wrap(
        reinterpret_cast<void*>(&acl_egl_swap_buffers_with_damage));
  }
  // The engine imports an AHardwareBuffer as an EGLImage via these two;
  // translate to a dma-buf import.
  if (std::strcmp(name, "eglGetNativeClientBufferANDROID") == 0)
    return gl_jit_wrap(
        reinterpret_cast<void*>(&acl_egl_get_native_client_buffer_android));
  if (std::strcmp(name, "eglCreateImageKHR") == 0)
    return gl_jit_wrap(reinterpret_cast<void*>(&acl_egl_create_image_khr));
  if (std::strcmp(name, "eglSetBlobCacheFuncsANDROID") == 0) {
    g_mesa_egl_set_blob_cache =
        reinterpret_cast<decltype(g_mesa_egl_set_blob_cache)>(
            g_mesa_egl_gpa(name));
    return g_mesa_egl_set_blob_cache == nullptr
               ? nullptr
               : gl_jit_wrap(
                     reinterpret_cast<void*>(&acl_egl_set_blob_cache_funcs));
  }
  if (std::strcmp(name, "glDebugMessageCallback") == 0 ||
      std::strcmp(name, "glDebugMessageCallbackKHR") == 0) {
    auto real = reinterpret_cast<GlDebugCallback>(g_mesa_egl_gpa(name));
    if (real == nullptr)
      return nullptr;
    g_mesa_gl_debug_callback.store(real, std::memory_order_release);
    return gl_jit_wrap(reinterpret_cast<void*>(&acl_gl_debug_message_callback));
  }
  // What libEGL.so forwards is the same function by name: a4l's own where it
  // has one (windows, swaps, the display).
  if (g_egl_bridge_fns != nullptr) {
    for (int i = 0; i < kEglSymCount; ++i) {
      if (std::strcmp(kEglForwardSyms[i], name) == 0 &&
          g_egl_bridge_fns[i] != nullptr)
        return gl_jit_wrap(g_egl_bridge_fns[i]);
    }
  }
  void* mesa = g_mesa_egl_gpa(name);
  if (mesa == nullptr && std::strcmp(name, "eglPresentationTimeANDROID") == 0)
    mesa = reinterpret_cast<void*>(&acl_egl_presentation_time_android);
  void* w = gl_jit_wrap(mesa);
  if (getenv("ACL_GL_DIAG") != nullptr)
    log::i(kTag, "eglGetProcAddress({}) -> mesa={} wrap={}", name, mesa, w);
  return w;
}

// ── Vulkan forwarder (bionic libvulkan.so -> host Mesa)
// ──────────────────────────────────────── Chromium's WebView Vulkan functor
// uses a4l's VkInstance/device (created by graphics_jni's gpu_dmabuf.cpp with
// the HOST glibc Mesa libvulkan). Chromium resolves every Vulkan entrypoint via
// vkGetInstanceProcAddr, so the staged bionic libvulkan.so forwards that ONE
// call here (under a donor %fs) and we hand back each pointer WRAPPED in a
// per-thread-donor trampoline — so Chromium and a4l share the same host Mesa
// loader (the instance handles match) and Chromium can call Vulkan directly
// from bionic %fs. Same shape as acl_egl_get_proc_address; runs under the donor
// %fs the forwarder set.
void* (*g_mesa_vk_gipa)(void*,
                        const char*) = nullptr;  // host vkGetInstanceProcAddr
void* (*g_mesa_vk_gdpa)(void*, const char*) =
    nullptr;  // host vkGetDeviceProcAddr (resolved lazily)

// ── One VkDevice for a4l and a WebView's GPU thread ────────────────────────
// A WebView drawing through the Vulkan functor rasters its tiles on its GPU
// thread, on a device that thread makes, and draws them into a4l's frame on
// a4l's device. Its a4l patch passes the tile images between the two as if
// they were one device, which they have to be: with two, V3DV fails the
// submits and the presenter stops. So that thread's vkCreateDevice is given
// a4l's device, and every use of its queue holds a4l's queue lock
// (graphics_jni's gpu_dmabuf.cpp), since a queue takes one caller at a time.
struct VkSharedDevice {
  std::atomic<void*> device{nullptr};
  std::atomic<void*> queue{nullptr};
  void (*lock)() = nullptr;
  void (*unlock)() = nullptr;
};
VkSharedDevice g_vk_shared;
std::mutex g_vk_shared_mu;

struct VkSharedQueueLock {
  explicit VkSharedQueueLock(bool on) : on_(on) {
    if (on_)
      g_vk_shared.lock();
  }
  ~VkSharedQueueLock() {
    if (on_)
      g_vk_shared.unlock();
  }
  VkSharedQueueLock(const VkSharedQueueLock&) = delete;
  VkSharedQueueLock& operator=(const VkSharedQueueLock&) = delete;

 private:
  bool on_;
};

// The calls that need the queue lock. Each has two host pointers: the
// instance's, which takes any device, and the shared device's own.
enum VkSharedFn {
  kVkQueueSubmit,
  kVkQueueSubmit2,
  kVkQueueSubmit2Khr,
  kVkQueueWaitIdle,
  kVkDeviceWaitIdle,
  kVkSharedFnCount
};
constexpr const char* kVkSharedFnNames[kVkSharedFnCount] = {
    "vkQueueSubmit", "vkQueueSubmit2", "vkQueueSubmit2KHR", "vkQueueWaitIdle",
    "vkDeviceWaitIdle"};
std::atomic<void*> g_vk_shared_host[2][kVkSharedFnCount];

// vkQueueSubmit and vkQueueSubmit2: (queue, count, infos, fence).
template <VkSharedFn Fn, int Level>
int vk_shared_submit(void* queue, unsigned n, const void* infos, void* fence) {
  auto host = reinterpret_cast<int (*)(void*, unsigned, const void*, void*)>(
      g_vk_shared_host[Level][Fn].load(std::memory_order_acquire));
  VkSharedQueueLock lk(queue != nullptr && queue == g_vk_shared.queue.load());
  return host(queue, n, infos, fence);
}
// vkQueueWaitIdle (a queue) and vkDeviceWaitIdle (a device, all its queues).
template <VkSharedFn Fn, int Level>
int vk_shared_wait_idle(void* handle) {
  auto host = reinterpret_cast<int (*)(void*)>(
      g_vk_shared_host[Level][Fn].load(std::memory_order_acquire));
  VkSharedQueueLock lk(handle != nullptr &&
                       (handle == g_vk_shared.queue.load() ||
                        handle == g_vk_shared.device.load()));
  return host(handle);
}
template <int Level>
void* vk_shared_wrapper(int fn) {
  switch (fn) {
    case kVkQueueSubmit:
      return reinterpret_cast<void*>(&vk_shared_submit<kVkQueueSubmit, Level>);
    case kVkQueueSubmit2:
      return reinterpret_cast<void*>(&vk_shared_submit<kVkQueueSubmit2, Level>);
    case kVkQueueSubmit2Khr:
      return reinterpret_cast<void*>(
          &vk_shared_submit<kVkQueueSubmit2Khr, Level>);
    case kVkQueueWaitIdle:
      return reinterpret_cast<void*>(
          &vk_shared_wait_idle<kVkQueueWaitIdle, Level>);
    case kVkDeviceWaitIdle:
      return reinterpret_cast<void*>(
          &vk_shared_wait_idle<kVkDeviceWaitIdle, Level>);
    default:
      return nullptr;
  }
}

// The start of VkDeviceCreateInfo, as far as the extension names.
struct VkSharedDeviceCreateInfo {
  int s_type;
  const void* next;
  unsigned flags;
  unsigned queue_count;
  const void* queues;
  unsigned layer_count;
  const char* const* layers;
  unsigned ext_count;
  const char* const* exts;
};

// Whether a4l's device will do for one made with these extensions. Those in
// core 1.1 need no enabling on a4l's 1.1 device, and the swapchain is asked
// for but not used: the WebView draws into a4l's frame.
bool vk_shared_device_covers(const VkSharedDeviceCreateInfo* ci,
                             const char* const* have,
                             std::uint32_t n_have) {
  static constexpr const char* kNotNeeded[] = {
      "VK_KHR_swapchain",
      "VK_KHR_bind_memory2",
      "VK_KHR_dedicated_allocation",
      "VK_KHR_descriptor_update_template",
      "VK_KHR_external_fence",
      "VK_KHR_external_memory",
      "VK_KHR_external_semaphore",
      "VK_KHR_get_memory_requirements2",
      "VK_KHR_maintenance1",
      "VK_KHR_maintenance2",
      "VK_KHR_maintenance3",
      "VK_KHR_sampler_ycbcr_conversion",
  };
  for (unsigned i = 0; ci != nullptr && i < ci->ext_count; ++i) {
    const char* want = ci->exts[i];
    if (want == nullptr)
      return false;
    bool ok = false;
    for (const char* k : kNotNeeded)
      ok = ok || std::strcmp(want, k) == 0;
    for (std::uint32_t j = 0; !ok && j < n_have; ++j)
      ok = std::strcmp(want, have[j]) == 0;
    if (!ok) {
      log::w(kTag,
             "vulkan: the WebView's device wants {}, which a4l's has not; "
             "it gets its own device",
             want);
      return false;
    }
  }
  return true;
}

// a4l's device for the calling thread, or nullptr for a device of its own:
// only a WebView's GPU thread shares, and only on the Vulkan functor path.
void* vk_shared_device_for_caller(const void* create_info) {
  static const bool vk_mode = getenv("ACL_WEBVIEW_VULKAN") != nullptr;
  if (!vk_mode)
    return nullptr;
  char thread[16] = {};
  pthread_getname_np(pthread_self(), thread, sizeof(thread));
  if (std::strncmp(thread, "Chrome_InProcGp", 15) != 0)
    return nullptr;
  std::lock_guard<std::mutex> lk(g_vk_shared_mu);
  using Handles = bool (*)(void**, void**, void**, void**, std::uint32_t*,
                           const char* const**, std::uint32_t*, void**);
  auto handles =
      reinterpret_cast<Handles>(dlsym(RTLD_DEFAULT, "acl_gpu_vk_handles"));
  auto ensure = reinterpret_cast<bool (*)()>(
      dlsym(RTLD_DEFAULT, "acl_gpu_vk_ensure_device"));
  auto lock = reinterpret_cast<void (*)()>(
      dlsym(RTLD_DEFAULT, "acl_gpu_vk_queue_lock"));
  auto unlock = reinterpret_cast<void (*)()>(
      dlsym(RTLD_DEFAULT, "acl_gpu_vk_queue_unlock"));
  // Without the lock the queue cannot be shared.
  if (handles == nullptr || ensure == nullptr || lock == nullptr ||
      unlock == nullptr || !ensure())
    return nullptr;
  void *inst = nullptr, *phys = nullptr, *dev = nullptr, *queue = nullptr,
       *features2 = nullptr;
  std::uint32_t qfam = 0, n = 0;
  const char* const* exts = nullptr;
  if (!handles(&inst, &phys, &dev, &queue, &qfam, &exts, &n, &features2) ||
      dev == nullptr || queue == nullptr)
    return nullptr;
  if (!vk_shared_device_covers(
          static_cast<const VkSharedDeviceCreateInfo*>(create_info), exts, n))
    return nullptr;
  g_vk_shared.lock = lock;
  g_vk_shared.unlock = unlock;
  g_vk_shared.queue.store(queue);
  g_vk_shared.device.store(dev);
  log::i(kTag, "vulkan: the WebView's GPU thread shares a4l's device");
  return dev;
}

std::atomic<void*> g_vk_host_create_device{nullptr};
int vk_shared_create_device(void* phys,
                            const void* info,
                            const void* alloc,
                            void** out) {
  if (out != nullptr) {
    if (void* dev = vk_shared_device_for_caller(info)) {
      *out = dev;
      return 0;  // VK_SUCCESS
    }
  }
  auto host =
      reinterpret_cast<int (*)(void*, const void*, const void*, void**)>(
          g_vk_host_create_device.load(std::memory_order_acquire));
  return host(phys, info, alloc, out);
}
// The shared device is a4l's to destroy.
std::atomic<void*> g_vk_host_destroy_device[2];
template <int Level>
void vk_shared_destroy_device(void* dev, const void* alloc) {
  if (dev != nullptr && dev == g_vk_shared.device.load())
    return;
  auto host = reinterpret_cast<void (*)(void*, const void*)>(
      g_vk_host_destroy_device[Level].load(std::memory_order_acquire));
  host(dev, alloc);
}

// a4l's device has no swapchain when it presents dma-bufs. The WebView looks
// the functions up, and fails its setup on a missing one, without ever
// calling them.
constexpr int kVkErrorExtensionNotPresent = -7;
int vk_no_create_swapchain(void*, const void*, const void*, void*) {
  return kVkErrorExtensionNotPresent;
}
void vk_no_destroy_swapchain(void*, std::uint64_t, const void*) {}
int vk_no_get_swapchain_images(void*, std::uint64_t, std::uint32_t*, void*) {
  return kVkErrorExtensionNotPresent;
}
int vk_no_acquire_next_image(void*,
                             std::uint64_t,
                             std::uint64_t,
                             std::uint64_t,
                             std::uint64_t,
                             std::uint32_t*) {
  return kVkErrorExtensionNotPresent;
}
int vk_no_queue_present(void*, const void*) {
  return kVkErrorExtensionNotPresent;
}
void* vk_no_swapchain_fn(const char* name) {
  if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
    return reinterpret_cast<void*>(&vk_no_create_swapchain);
  if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
    return reinterpret_cast<void*>(&vk_no_destroy_swapchain);
  if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0)
    return reinterpret_cast<void*>(&vk_no_get_swapchain_images);
  if (std::strcmp(name, "vkAcquireNextImageKHR") == 0)
    return reinterpret_cast<void*>(&vk_no_acquire_next_image);
  if (std::strcmp(name, "vkQueuePresentKHR") == 0)
    return reinterpret_cast<void*>(&vk_no_queue_present);
  return nullptr;
}

// The host's `name`, or a4l's entry in front of it. Level 0 is the
// instance's pointer, which takes any device; level 1 is the shared
// device's own.
template <int Level>
void* vk_shared_entry(const char* name, void* host) {
  if (host == nullptr)
    return nullptr;
  for (int fn = 0; fn < kVkSharedFnCount; ++fn) {
    if (std::strcmp(name, kVkSharedFnNames[fn]) == 0) {
      g_vk_shared_host[Level][fn].store(host, std::memory_order_release);
      return vk_shared_wrapper<Level>(fn);
    }
  }
  if (std::strcmp(name, "vkDestroyDevice") == 0) {
    g_vk_host_destroy_device[Level].store(host, std::memory_order_release);
    return reinterpret_cast<void*>(&vk_shared_destroy_device<Level>);
  }
  return host;
}

// ── AHardwareBuffer import
// (VK_ANDROID_external_memory_android_hardware_buffer) A WebView drawing with
// Vulkan imports each video frame, an AHardwareBuffer from an image reader,
// into its device. The host's driver knows dma-bufs, not AHardwareBuffers, and
// a4l's AHardwareBuffer is a dma-buf, so the three calls of an import are
// answered here:
//   vkGetAndroidHardwareBufferPropertiesANDROID  the dma-buf's size and
//       memory types, and the Vulkan format of its layout;
//   vkCreateImage  an image for that handle type becomes one with the
//       dma-buf's modifier and plane layout;
//   vkAllocateMemory  an AHardwareBuffer import becomes a dma-buf import.
// vkCreateImage is not told which buffer the image is for, so it uses the
// last one its thread asked the properties of, which is the order an import
// goes in. Single-plane RGBA only: what a4l hands an image reader.
bool (*g_ahb_dmabuf_fn)(const void*, AhbDmabuf*) = nullptr;

constexpr int kVkSuccess = 0;
constexpr int kVkErrorFormatNotSupported = -11;
constexpr int kVkErrorInvalidExternalHandle = -1000072003;
constexpr std::uint32_t kVkStructExternalMemoryImageCreateInfo = 1000072001;
constexpr std::uint32_t kVkStructImportMemoryFdInfo = 1000074000;
constexpr std::uint32_t kVkStructMemoryFdProperties = 1000074001;
constexpr std::uint32_t kVkStructMemoryDedicatedAllocateInfo = 1000127001;
constexpr std::uint32_t kVkStructAhbFormatProperties = 1000129002;
constexpr std::uint32_t kVkStructImportAhbInfo = 1000129003;
constexpr std::uint32_t kVkStructDrmModifierExplicitCreateInfo = 1000158004;
constexpr std::uint32_t kVkHandleTypeDmaBuf = 0x200;
constexpr std::uint32_t kVkHandleTypeAhb = 0x400;
constexpr std::uint32_t kVkFormatR8G8B8A8Unorm = 37;
constexpr std::uint32_t kVkTilingDrmFormatModifier = 1000158000;
constexpr std::uint32_t kDrmFormatAbgr8888 = 0x34324241;  // 'AB24'
constexpr std::uint32_t kDrmFormatXbgr8888 = 0x34324258;  // 'XB24'

struct VkAhbChain {
  std::uint32_t s_type;
  const VkAhbChain* next;
};
struct VkAhbProperties {
  std::uint32_t s_type;
  VkAhbChain* next;
  std::uint64_t allocation_size;
  std::uint32_t memory_type_bits;
};
struct VkAhbFormatProperties {
  std::uint32_t s_type;
  VkAhbChain* next;
  std::uint32_t format;
  std::uint64_t external_format;
  std::uint32_t format_features;
  std::uint32_t components[4];
  std::uint32_t ycbcr_model;
  std::uint32_t ycbcr_range;
  std::uint32_t x_chroma_offset;
  std::uint32_t y_chroma_offset;
};
struct VkAhbMemoryFdProperties {
  std::uint32_t s_type;
  void* next;
  std::uint32_t memory_type_bits;
};
struct VkAhbImageCreateInfo {
  std::uint32_t s_type;
  const VkAhbChain* next;
  std::uint32_t flags;
  std::uint32_t image_type;
  std::uint32_t format;
  std::uint32_t extent[3];
  std::uint32_t mip_levels;
  std::uint32_t array_layers;
  std::uint32_t samples;
  std::uint32_t tiling;
  std::uint32_t usage;
  std::uint32_t sharing_mode;
  std::uint32_t queue_family_count;
  const std::uint32_t* queue_families;
  std::uint32_t initial_layout;
};
struct VkAhbExternalMemoryImageCreateInfo {
  std::uint32_t s_type;
  const void* next;
  std::uint32_t handle_types;
};
struct VkAhbSubresourceLayout {
  std::uint64_t offset;
  std::uint64_t size;
  std::uint64_t row_pitch;
  std::uint64_t array_pitch;
  std::uint64_t depth_pitch;
};
struct VkAhbDrmModifierExplicitCreateInfo {
  std::uint32_t s_type;
  const void* next;
  std::uint64_t modifier;
  std::uint32_t plane_count;
  const VkAhbSubresourceLayout* plane_layouts;
};
struct VkAhbMemoryAllocateInfo {
  std::uint32_t s_type;
  const VkAhbChain* next;
  std::uint64_t allocation_size;
  std::uint32_t memory_type_index;
};
struct VkAhbImportInfo {
  std::uint32_t s_type;
  const void* next;
  const void* buffer;
};
struct VkAhbImportMemoryFdInfo {
  std::uint32_t s_type;
  const void* next;
  std::uint32_t handle_type;
  int fd;
};
struct VkAhbDedicatedAllocateInfo {
  std::uint32_t s_type;
  const void* next;
  std::uint64_t image;
  std::uint64_t buffer;
};

// The buffer `ahb` is, if it is one this import handles.
bool vk_ahb_dmabuf(const void* ahb, AhbDmabuf* out) {
  if (ahb == nullptr || g_ahb_dmabuf_fn == nullptr ||
      !g_ahb_dmabuf_fn(ahb, out) || out->fd < 0)
    return false;
  return out->plane_count == 1 && (out->drm_format == kDrmFormatAbgr8888 ||
                                   out->drm_format == kDrmFormatXbgr8888);
}

// The buffer this thread last asked the properties of.
thread_local AhbDmabuf t_vk_ahb_last{-1, 0, 0, 0, 0, 0, 0, 0};

int vk_ahb_get_properties(void* device, const void* ahb, void* out) {
  auto* props = static_cast<VkAhbProperties*>(out);
  AhbDmabuf buf{};
  if (props == nullptr || !vk_ahb_dmabuf(ahb, &buf)) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true))
      log::w(kTag,
             "vulkan: an AHardwareBuffer that is not single-plane RGBA "
             "cannot be imported");
    return kVkErrorInvalidExternalHandle;
  }
  auto fd_props = reinterpret_cast<int (*)(void*, std::uint32_t, int, void*)>(
      g_mesa_vk_gdpa(device, "vkGetMemoryFdPropertiesKHR"));
  const off_t size = lseek(buf.fd, 0, SEEK_END);
  if (fd_props == nullptr || size <= 0)
    return kVkErrorInvalidExternalHandle;
  VkAhbMemoryFdProperties mp{kVkStructMemoryFdProperties, nullptr, 0};
  const int r = fd_props(device, kVkHandleTypeDmaBuf, buf.fd, &mp);
  if (r != kVkSuccess)
    return r;
  props->allocation_size = static_cast<std::uint64_t>(size);
  props->memory_type_bits = mp.memory_type_bits;
  for (VkAhbChain* c = props->next; c != nullptr;
       c = const_cast<VkAhbChain*>(c->next)) {
    if (c->s_type != kVkStructAhbFormatProperties)
      continue;
    auto* fp = reinterpret_cast<VkAhbFormatProperties*>(c);
    fp->format = kVkFormatR8G8B8A8Unorm;
    fp->external_format = buf.drm_format;
    // Sampled, with linear filtering.
    fp->format_features = 0x1 | 0x1000;
    for (std::uint32_t& swizzle : fp->components)
      swizzle = 0;        // identity
    fp->ycbcr_model = 0;  // RGB identity
    fp->ycbcr_range = 0;  // full
    fp->x_chroma_offset = 0;
    fp->y_chroma_offset = 0;
  }
  t_vk_ahb_last = buf;
  return kVkSuccess;
}

// The image's handle types, if it is for an AHardwareBuffer.
bool vk_ahb_image(const VkAhbImageCreateInfo* ci) {
  for (const VkAhbChain* c = ci != nullptr ? ci->next : nullptr; c != nullptr;
       c = c->next) {
    if (c->s_type == kVkStructExternalMemoryImageCreateInfo)
      return (reinterpret_cast<const VkAhbExternalMemoryImageCreateInfo*>(c)
                  ->handle_types &
              kVkHandleTypeAhb) != 0;
  }
  return false;
}

std::atomic<void*> g_vk_host_create_image[2];
template <int Level>
int vk_ahb_create_image(void* device,
                        const void* info,
                        const void* alloc,
                        void* out) {
  auto host = reinterpret_cast<int (*)(void*, const void*, const void*, void*)>(
      g_vk_host_create_image[Level].load(std::memory_order_acquire));
  const auto* ci = static_cast<const VkAhbImageCreateInfo*>(info);
  if (!vk_ahb_image(ci))
    return host(device, info, alloc, out);
  const AhbDmabuf buf = t_vk_ahb_last;
  if (buf.fd < 0 || ci->format != kVkFormatR8G8B8A8Unorm ||
      ci->extent[0] > buf.width || ci->extent[1] > buf.height)
    return kVkErrorFormatNotSupported;
  const VkAhbSubresourceLayout plane{buf.offset, 0, buf.stride, 0, 0};
  const VkAhbDrmModifierExplicitCreateInfo layout{
      kVkStructDrmModifierExplicitCreateInfo, nullptr, buf.modifier, 1, &plane};
  const VkAhbExternalMemoryImageCreateInfo ext{
      kVkStructExternalMemoryImageCreateInfo, &layout, kVkHandleTypeDmaBuf};
  VkAhbImageCreateInfo mine = *ci;
  mine.next = reinterpret_cast<const VkAhbChain*>(&ext);
  mine.tiling = kVkTilingDrmFormatModifier;
  int r = host(device, &mine, alloc, out);
  if (r != kVkSuccess) {
    // A driver that takes fewer uses of an image with a modifier: sampling
    // and copying from, which is what a video frame is for.
    mine.usage &= 0x1 | 0x4;  // TRANSFER_SRC | SAMPLED
    r = host(device, &mine, alloc, out);
  }
  return r;
}

std::atomic<void*> g_vk_host_allocate_memory[2];
template <int Level>
int vk_ahb_allocate_memory(void* device,
                           const void* info,
                           const void* alloc,
                           void* out) {
  auto host = reinterpret_cast<int (*)(void*, const void*, const void*, void*)>(
      g_vk_host_allocate_memory[Level].load(std::memory_order_acquire));
  const auto* ai = static_cast<const VkAhbMemoryAllocateInfo*>(info);
  const VkAhbImportInfo* import = nullptr;
  const VkAhbDedicatedAllocateInfo* dedicated = nullptr;
  for (const VkAhbChain* c = ai != nullptr ? ai->next : nullptr; c != nullptr;
       c = c->next) {
    if (c->s_type == kVkStructImportAhbInfo)
      import = reinterpret_cast<const VkAhbImportInfo*>(c);
    else if (c->s_type == kVkStructMemoryDedicatedAllocateInfo)
      dedicated = reinterpret_cast<const VkAhbDedicatedAllocateInfo*>(c);
  }
  if (import == nullptr)
    return host(device, info, alloc, out);
  AhbDmabuf buf{};
  if (!vk_ahb_dmabuf(import->buffer, &buf))
    return kVkErrorInvalidExternalHandle;
  // The driver owns the descriptor of an import that succeeds.
  const int fd = fcntl(buf.fd, F_DUPFD_CLOEXEC, 0);
  if (fd < 0)
    return kVkErrorInvalidExternalHandle;
  VkAhbImportMemoryFdInfo fd_info{kVkStructImportMemoryFdInfo, nullptr,
                                  kVkHandleTypeDmaBuf, fd};
  VkAhbDedicatedAllocateInfo mine_dedicated{};
  if (dedicated != nullptr) {
    mine_dedicated = *dedicated;
    mine_dedicated.next = nullptr;
    fd_info.next = &mine_dedicated;
  }
  VkAhbMemoryAllocateInfo mine = *ai;
  mine.next = reinterpret_cast<const VkAhbChain*>(&fd_info);
  const int r = host(device, &mine, alloc, out);
  if (r != kVkSuccess)
    close(fd);
  return r;
}

// The host's `name`, or the AHardwareBuffer import's entry in front of it.
// Level 0 is the instance's pointer and level 1 a device's own, kept as one:
// the devices of a process are one driver's.
template <int Level>
void* vk_ahb_entry(const char* name, void* host) {
  if (std::strcmp(name, "vkGetAndroidHardwareBufferPropertiesANDROID") == 0)
    return reinterpret_cast<void*>(&vk_ahb_get_properties);
  if (host == nullptr)
    return nullptr;
  if (std::strcmp(name, "vkCreateImage") == 0) {
    g_vk_host_create_image[Level].store(host, std::memory_order_release);
    return reinterpret_cast<void*>(&vk_ahb_create_image<Level>);
  }
  if (std::strcmp(name, "vkAllocateMemory") == 0) {
    g_vk_host_allocate_memory[Level].store(host, std::memory_order_release);
    return reinterpret_cast<void*>(&vk_ahb_allocate_memory<Level>);
  }
  return host;
}

void* acl_vk_get_device_proc_addr(void* device, const char* name) {
  if (g_mesa_vk_gdpa == nullptr || name == nullptr)
    return nullptr;
  void* host = reinterpret_cast<void*>(g_mesa_vk_gdpa(device, name));
  host = vk_ahb_entry<1>(name, host);
  if (device != nullptr && device == g_vk_shared.device.load()) {
    if (host == nullptr)
      host = vk_no_swapchain_fn(name);
    else
      host = vk_shared_entry<1>(name, host);
  }
  return gl_jit_wrap(host);
}

void* acl_vk_get_instance_proc_addr(void* instance, const char* name) {
  if (g_mesa_vk_gipa == nullptr || name == nullptr)
    return nullptr;
  // Keep the proc-addr chain going through a4l (each returns a %fs-wrapped a4l
  // entry, not a raw host pointer) so every function Chromium later calls runs
  // under a donor %fs.
  if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
    return gl_jit_wrap(reinterpret_cast<void*>(&acl_vk_get_instance_proc_addr));
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
    if (g_mesa_vk_gdpa == nullptr)
      g_mesa_vk_gdpa = reinterpret_cast<void* (*)(void*, const char*)>(
          g_mesa_vk_gipa(instance, "vkGetDeviceProcAddr"));
    return gl_jit_wrap(reinterpret_cast<void*>(&acl_vk_get_device_proc_addr));
  }
  void* host = reinterpret_cast<void*>(g_mesa_vk_gipa(instance, name));
  void* entry = vk_shared_entry<0>(name, vk_ahb_entry<0>(name, host));
  if (host != nullptr && std::strcmp(name, "vkCreateDevice") == 0) {
    g_vk_host_create_device.store(host, std::memory_order_release);
    entry = reinterpret_cast<void*>(&vk_shared_create_device);
  }
  void* w = gl_jit_wrap(entry);
  if (getenv("ACL_VK_DIAG") != nullptr)
    log::i(kTag, "vkGetInstanceProcAddr({}) -> host={} wrap={}", name, host, w);
  return w;
}

// Phase 3: acl-supplied hooks to back the app's NATIVE EGL with a4l's GL device
// (see header). Set by the runtime; read by the two overrides below and by
// install_gl_forwarders. Run under the donor %fs.
NativeGlHooks g_native_gl_hooks;

// eglGetNativeClientBufferANDROID: host Mesa lacks it. As on Android the client
// buffer is the ANativeWindowBuffer two pointers into the AHardwareBuffer (see
// gfx/ahardware_buffer.h): ANGLE works the address out for itself.
void* acl_egl_get_native_client_buffer_android(void* ahb) {
  return ahb == nullptr ? nullptr : static_cast<char*>(ahb) + 2 * sizeof(void*);
}

// eglCreateImageKHR: translate the engine's AHardwareBuffer import
// (EGL_NATIVE_BUFFER_ANDROID, value 0x3140) into a dma-buf EGLImage via the
// runtime-installed hook; forward every other target to Mesa unchanged. Runs
// under a donor %fs (the gpa wrapper swapped), so calling Mesa here is safe.
void* acl_egl_create_image_khr(void* dpy,
                               void* ctx,
                               unsigned target,
                               void* buffer,
                               const int* attribs) {
  constexpr unsigned kEglNativeBufferAndroid = 0x3140;
  static void* (*mesa_create_image)(void*, void*, unsigned, void*, const int*) =
      nullptr;
  if (mesa_create_image == nullptr && g_mesa_egl_gpa != nullptr)
    mesa_create_image = reinterpret_cast<decltype(mesa_create_image)>(
        g_mesa_egl_gpa("eglCreateImageKHR"));
  if (mesa_create_image == nullptr)
    return nullptr;
  if (target == kEglNativeBufferAndroid &&
      g_native_gl_hooks.egl_image_from_client_buffer != nullptr)
    return g_native_gl_hooks.egl_image_from_client_buffer(
        dpy, buffer, attribs, reinterpret_cast<void*>(mesa_create_image));
  return mesa_create_image(dpy, ctx, target, buffer, attribs);
}

// eglGetDisplay override: hand back a4l's EGLDisplay so the app's EGL shares
// a4l's one Wayland connection (its window surface will live on a4l's
// wl_surface). The display_id arg is ignored.
bool run_has_no_window() {
  return g_native_gl_hooks.no_window != nullptr &&
         g_native_gl_hooks.no_window(g_native_gl_hooks.user);
}

void* g_mesa_egl_query_string = nullptr;
// eglQueryString. In a run without a window the display's extensions are told
// without EGL_ANDROID_native_fence_sync. Chromium's GPU process takes it as
// the sign that it can show its frames through ASurfaceControl, of which a4l
// has the names only (acl_libandroid.c); without it the process draws into an
// EGL window on the Surface it was sent, which a4l shows. Chromium also goes by
// the EGL driver's name: see acl_no_native_fence, set where GL is wired.
const char* acl_native_egl_query_string(void* dpy, int name) {
  using Query = const char* (*)(void*, int);
  const char* s = reinterpret_cast<Query>(g_mesa_egl_query_string)(dpy, name);
  constexpr int kExtensions = 0x3055;
  if (s == nullptr || dpy == nullptr || name != kExtensions ||
      !run_has_no_window())
    return s;
  static std::mutex mu;
  static std::map<const char*, std::string> told;  // a string for each display
  std::lock_guard<std::mutex> lk(mu);
  const auto [it, added] = told.try_emplace(s, s);
  if (added) {
    constexpr std::string_view kFence = "EGL_ANDROID_native_fence_sync";
    if (const auto at = it->second.find(kFence); at != std::string::npos)
      it->second.erase(at, kFence.size());
  }
  return it->second.c_str();
}
void* acl_native_egl_get_display(void*) {
  void* d = g_native_gl_hooks.get_display != nullptr
                ? g_native_gl_hooks.get_display(g_native_gl_hooks.user)
                : nullptr;
  if (d != nullptr)
    g_acl_egl_display.store(d, std::memory_order_release);
  return d;
}
// eglCreateWindowSurface override: a wl_egl_window-backed EGLSurface on a4l's
// session wl_surface, matching the app's chosen config. Any ANativeWindow but
// one from another process is that one GL surface, as in the egl10
// create_window_surface hook. Args: dpy, config, win, attribs.
void* acl_native_egl_create_window_surface(void*,
                                           void* config,
                                           void* window,
                                           const void*) {
  return g_native_gl_hooks.create_window_surface != nullptr
             ? g_native_gl_hooks.create_window_surface(g_native_gl_hooks.user,
                                                       config, window)
             : nullptr;
}
// Offscreen surfaces where the display has no pbuffer configs (see
// NativeGlHooks::offscreen_on_window). EGL constants spelled out: this file
// does not include EGL headers.
void* g_mesa_egl_choose_config = nullptr;
void* g_mesa_egl_create_pbuffer = nullptr;
constexpr int kEglNone = 0x3038;
constexpr int kEglSurfaceType = 0x3033;
constexpr int kEglPbufferBit = 0x0001;
constexpr int kEglWindowBit = 0x0004;
constexpr int kEglWidth = 0x3057;
constexpr int kEglHeight = 0x3056;
bool offscreen_on_window() {
  return g_native_gl_hooks.offscreen_on_window != nullptr &&
         g_native_gl_hooks.offscreen_on_window(g_native_gl_hooks.user);
}
// Set once a pbuffer config was asked for and Mesa had none: the config the
// engine was given is a window config, and its pbuffer is made an offscreen
// window too (Mesa 25.0's Wayland platform, under Chromium's GPU thread).
std::atomic<bool> g_pbuffer_on_window{false};
// eglGetConfigAttrib. Where a pbuffer is made an offscreen window, a window's
// config is one for pbuffers too, and says so: Chromium's EGL goes through the
// display's configs itself, for one that does both.
void* g_mesa_egl_get_config_attrib = nullptr;
unsigned int acl_native_egl_get_config_attrib(void* dpy,
                                              void* config,
                                              int attribute,
                                              int* value) {
  using Fn = unsigned int (*)(void*, void*, int, int*);
  if (gfx::egl_attrib_is_androids(attribute) && value != nullptr) {
    *value = 1;
    return 1u;
  }
  const unsigned int ok = reinterpret_cast<Fn>(g_mesa_egl_get_config_attrib)(
      dpy, config, attribute, value);
  if (ok != 0u && attribute == kEglSurfaceType && value != nullptr &&
      (*value & kEglWindowBit) != 0 && offscreen_on_window())
    *value |= kEglPbufferBit;
  return ok;
}
// Mesa's eglChooseConfig, with the configs a window can be made for first.
unsigned int choose_ordered(void* dpy,
                            const int* attribs,
                            void* configs,
                            int config_size,
                            int* num_config) {
  using Fn = unsigned int (*)(void*, const int*, void*, int, int*);
  const auto real = reinterpret_cast<Fn>(g_mesa_egl_choose_config);
  if (configs == nullptr || config_size <= 0 ||
      g_native_gl_hooks.order_configs == nullptr)
    return real(dpy, attribs, configs, config_size, num_config);
  // Mesa is asked for more configs than the engine wants, so that the runtime
  // can put one a window can be made for first, even for an engine that asks
  // for a single config.
  static constexpr int kAsk = 128;
  void* many[kAsk];
  int found = 0;
  const unsigned int ok =
      real(dpy, attribs, static_cast<void*>(many), kAsk, &found);
  if (ok == 0u)
    return ok;
  if (found > kAsk)
    found = kAsk;
  const int kept =
      g_native_gl_hooks.order_configs(g_native_gl_hooks.user, dpy, many, found);
  if (kept >= 0 && kept < found)
    found = kept;
  const int given = found < config_size ? found : config_size;
  void** out = static_cast<void**>(configs);
  for (int i = 0; i < given; ++i)
    out[i] = many[i];
  if (num_config != nullptr)
    *num_config = given;
  return ok;
}
// eglChooseConfig override. Args: dpy, attrib_list, configs, config_size,
// num_config.
unsigned int acl_native_egl_choose_config(void* dpy,
                                          const int* attribs,
                                          void* configs,
                                          int config_size,
                                          int* num_config) {
  if (g_mesa_egl_choose_config == nullptr)
    return 0u;
  const std::vector<int> known = gfx::egl_android_attribs_dropped(attribs);
  if (!known.empty())
    attribs = known.data();
  // A bounded copy with the surface type's pbuffer bit made a window bit. A
  // list longer than any real one is not rewritten.
  static constexpr int kMaxPairs = 64;
  int copy[2 * kMaxPairs + 1];
  int n = 0;
  bool can_rewrite = false;
  if (attribs != nullptr) {
    while (n < 2 * kMaxPairs && attribs[n] != kEglNone) {
      copy[n] = attribs[n];
      copy[n + 1] = attribs[n + 1];
      if (attribs[n] == kEglSurfaceType &&
          (attribs[n + 1] & kEglPbufferBit) != 0) {
        copy[n + 1] = (attribs[n + 1] & ~kEglPbufferBit) | kEglWindowBit;
        can_rewrite = true;
      }
      n += 2;
    }
    can_rewrite = can_rewrite && attribs[n] == kEglNone;
    copy[n] = kEglNone;
  }
  // A display known to have no pbuffers is asked for window configs at once.
  if (can_rewrite && offscreen_on_window())
    return choose_ordered(dpy, copy, configs, config_size, num_config);
  int found = 0;
  unsigned int ok = choose_ordered(dpy, attribs, configs, config_size, &found);
  // Otherwise where nothing matched a request for a pbuffer, ask again for a
  // window config, as the Java EGL does (egl10_jni.cpp): on Android one config
  // serves both, and the pbuffer made with it is an offscreen window.
  if (ok != 0u && found == 0 && can_rewrite &&
      g_native_gl_hooks.create_offscreen_surface != nullptr) {
    ok = choose_ordered(dpy, copy, configs, config_size, &found);
    if (ok != 0u && found > 0)
      g_pbuffer_on_window.store(true, std::memory_order_relaxed);
  }
  // More samples a pixel than this GPU has a config for: answered with the
  // most it has, down to none, as the Java EGL does (egl10_jni.cpp).
  if (ok != 0u && found == 0) {
    const int asked = gfx::egl_samples_asked(attribs);
    for (int samples = asked / 2; asked > 1 && found == 0; samples /= 2) {
      const std::vector<int> fewer = gfx::egl_samples_lowered(attribs, samples);
      if (fewer.empty())
        break;
      ok = choose_ordered(dpy, fewer.data(), configs, config_size, &found);
      if (ok == 0u)
        break;
      if (found > 0) {
        static std::once_flag said;
        std::call_once(said, [&] {
          log::i("acl.ndk",
                 "eglChooseConfig: no config with {} samples on this display; "
                 "answering with {}",
                 asked, samples < 2 ? 0 : samples);
        });
      }
      if (samples < 2)
        break;
    }
  }
  if (ok == 0u || found == 0) {
    // Said once, with what was asked: an engine that finds no config stops.
    static std::once_flag logged;
    std::call_once(logged, [&] {
      std::string asked;
      for (int i = 0;
           attribs != nullptr && i < 2 * kMaxPairs && attribs[i] != kEglNone;
           i += 2)
        asked += fmt::format(" {:#x}={:#x}", attribs[i], attribs[i + 1]);
      log::w("acl.ndk", "eglChooseConfig: {} for{}",
             ok != 0u ? "no config matches" : "failed", asked);
    });
  }
  if (num_config != nullptr)
    *num_config = found;
  return ok;
}
// eglCreatePbufferSurface override. Args: dpy, config, attrib_list.
void* acl_native_egl_create_pbuffer_surface(void* dpy,
                                            void* config,
                                            const int* attribs) {
  if ((offscreen_on_window() ||
       g_pbuffer_on_window.load(std::memory_order_relaxed)) &&
      g_native_gl_hooks.create_offscreen_surface != nullptr) {
    int w = 1, h = 1;
    for (int i = 0; attribs != nullptr && i < 64 && attribs[i] != kEglNone;
         i += 2) {
      if (attribs[i] == kEglWidth)
        w = attribs[i + 1];
      else if (attribs[i] == kEglHeight)
        h = attribs[i + 1];
    }
    return g_native_gl_hooks.create_offscreen_surface(g_native_gl_hooks.user,
                                                      config, w, h);
  }
  using Fn = void* (*)(void*, void*, const int*);
  return g_mesa_egl_create_pbuffer != nullptr
             ? reinterpret_cast<Fn>(g_mesa_egl_create_pbuffer)(dpy, config,
                                                               attribs)
             : nullptr;
}
// eglDestroySurface override. Args: dpy, surface. The runtime is told first, so
// that a window it made for the engine lets go of the handle before Mesa is
// free to hand it out again.
void* g_mesa_egl_destroy_surface = nullptr;
unsigned int acl_native_egl_destroy_surface(void* dpy, void* surface) {
  if (g_native_gl_hooks.surface_destroyed != nullptr)
    g_native_gl_hooks.surface_destroyed(surface, g_native_gl_hooks.user);
  using Fn = unsigned int (*)(void*, void*);
  return g_mesa_egl_destroy_surface != nullptr
             ? reinterpret_cast<Fn>(g_mesa_egl_destroy_surface)(dpy, surface)
             : 0u;
}
// Mesa's real eglSwapBuffers, saved before the bridge slot is redirected to the
// shim below.
void* g_mesa_egl_swap = nullptr;
// eglSwapBuffers override: if `surface` is a TextureView SurfaceTexture
// producer window, the runtime reads it back + feeds the consumer + swaps (via
// the GlWindow) and returns true; otherwise forward to Mesa's real
// eglSwapBuffers. Runs on a GL donor thread under the donor (glibc) %fs, so
// both the hook's glReadPixels and the direct Mesa call are %fs-correct with
// the app's context current.
unsigned int acl_native_egl_swap_buffers(void* dpy, void* surface) {
  if (g_native_gl_hooks.swap_surface != nullptr &&
      g_native_gl_hooks.swap_surface(surface, g_native_gl_hooks.user))
    return 1u;  // EGL_TRUE
  return g_mesa_egl_swap != nullptr
             ? reinterpret_cast<unsigned int (*)(void*, void*)>(
                   g_mesa_egl_swap)(dpy, surface)
             : 0u;
}

unsigned acl_egl_swap_buffers_with_damage(void* dpy,
                                          void* surface,
                                          const int* rects,
                                          int n) {
  if (g_native_gl_hooks.swap_surface != nullptr &&
      g_native_gl_hooks.swap_surface(surface, g_native_gl_hooks.user))
    return 1u;  // EGL_TRUE
  return g_mesa_swap_damage.load(std::memory_order_acquire)(dpy, surface, rects,
                                                            n);
}

// dlopen host Mesa, resolve the ABI-ordered symbols into two bridges, and write
// their addresses into the loaded bionic forwarder libs. `rt` is used only to
// reach the already-loaded forwarder libs via the bionic linker (load() of an
// already-open lib returns its handle). No-op unless ACL_GL_FORWARD. True once
// the app has mapped a bionic GL forwarder (libEGL/libGLESv2/libGLESv3) from
// the sysroot — i.e. it actually uses GL. The forwarders are DT_NEEDED deps of
// the app's GL lib, so they are mapped by the time load_library() (which then
// calls install_gl_forwarders) returns. Scans /proc/self/maps.
static bool gl_forwarder_mapped(const char* sysroot) {
#if defined(__x86_64__) || defined(__aarch64__)
  if (sysroot == nullptr)
    return false;
  FILE* f = std::fopen("/proc/self/maps", "re");
  if (f == nullptr)
    return false;
  char line[4096];
  bool found = false;
  const std::size_t slen = std::strlen(sysroot);
  while (std::fgets(line, sizeof line, f) != nullptr) {
    const char* p = std::strstr(line, sysroot);
    if (p == nullptr)
      continue;
    const char* base =
        p + slen;  // the path segment right after the sysroot dir
    if (std::strstr(base, "/libGLESv2.so") != nullptr ||
        std::strstr(base, "/libGLESv3.so") != nullptr ||
        std::strstr(base, "/libEGL.so") != nullptr) {
      found = true;
      break;
    }
  }
  std::fclose(f);
  return found;
#else
  (void)sysroot;
  return false;
#endif
}

// Whether `path` is a library known to dlopen the GL libraries on a thread of
// its own instead of naming them as dependencies: Chromium's WebView, whose GPU
// thread opens them at its first use.
static bool opens_gl_on_demand(const char* path) {
  const char* base = std::strrchr(path, '/');
  base = base != nullptr ? base + 1 : path;
  return std::strcmp(base, "libwebviewchromium.so") == 0;
}

// Whether another library in the directory of `path` (the app's lib/<abi>)
// links a GL forwarder. Unity's libmain.so links no GL; it dlopens
// libunity.so, which links libEGL.so, through bionic's own dlopen, which a4l
// does not see: nothing wired the forwarders, and Unity's first eglGetDisplay
// read through an empty bridge. A library beside it that links GL says the app
// will use it, whichever loader opens that library. Each directory is read
// once.
static bool gl_linked_beside(const char* path) {
  const char* slash = std::strrchr(path, '/');
  if (slash == nullptr)
    return false;
  const std::string dir(path, slash);
  // a4l's own staged libraries (WebView's plat support) are not the app's.
  if (const char* sr = getenv("ACL_BIONIC_SYSROOT"); sr != nullptr && dir == sr)
    return false;
  static std::mutex mu;
  static std::vector<std::pair<std::string, bool>> seen;
  std::lock_guard<std::mutex> lk(mu);
  for (const auto& [d, gl] : seen)
    if (d == dir)
      return gl;
  static const char* const kGl[] = {"libEGL.so", "libGLESv2.so", "libGLESv3.so",
                                    "libGLESv1_CM.so"};
  bool gl = false;
  if (DIR* dp = ::opendir(dir.c_str())) {
    while (const dirent* e = ::readdir(dp)) {
      const std::string name = e->d_name;
      if (name.size() < 4 || name.compare(name.size() - 3, 3, ".so") != 0)
        continue;
      if (elf_needs_any((dir + "/" + name).c_str(), kGl, 4)) {
        gl = true;
        break;
      }
    }
    ::closedir(dp);
  }
  seen.emplace_back(dir, gl);
  return gl;
}

void install_gl_forwarders(BionicRuntime* rt, bool opens_gl_itself) {
#if defined(__x86_64__) || defined(__aarch64__)
  const char* sysroot = getenv("ACL_BIONIC_SYSROOT");
  if (sysroot == nullptr)
    return;
  // Wire the host-Mesa GL bridge when the app has actually loaded the forwarder
  // libGLESv2.so (it uses GL) — or when forced via ACL_GL_FORWARD. The
  // forwarder .so is STAGED for every app, so gating the bridge purely on the
  // env var meant any GL app that didn't set it crashed inside the forwarder
  // stubs (they dereference a then-null acl_gl_gles_bridge — e.g. Telegram's GL
  // intro faulting in glGetShaderiv). Checking the mapping makes GL "just work"
  // with no flag, while non-GL apps (which never map a forwarder) still skip
  // the Mesa dlopen + donor-thread pool.
  //
  // A library that opens libEGL.so and libGLESv2.so with dlopen has neither
  // mapped when it is loaded, and by the time it has, nothing calls this
  // again: its first GL call would go through an unwired stub. For such a
  // library (opens_gl_itself) the bridge is wired now.
  if (getenv("ACL_GL_FORWARD") == nullptr && !opens_gl_itself &&
      !gl_forwarder_mapped(sysroot))
    return;
  static std::atomic<bool> done{false};
  if (done.exchange(true))
    return;

  // Host Mesa first, so the donor thread's static TLS includes Mesa's
  // initial-exec TLS.
  void* megl = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
  void* mgles = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
  if (megl == nullptr || mgles == nullptr) {
    log::w(kTag, "GL forward: host Mesa dlopen failed (EGL={} GLESv2={})",
           megl != nullptr, mgles != nullptr);
    return;
  }
  ensure_gl_donor_pool();
  const int npub = g_gl_donor_published.load(std::memory_order_acquire);
  if (npub == 0) {
    log::w(kTag, "GL forward: no donor %fs");
    return;
  }

  // Extension entry points (glEGLImageTargetTexture2DOES, egl*ImageKHR, …) are
  // NOT exported as direct symbols by Mesa's libGLESv2/libEGL — they resolve
  // only via eglGetProcAddress. dlsym returns null for them, leaving a null
  // bridge slot that a forwarder would call into (SIGSEGV). Fall back to Mesa's
  // eglGetProcAddress so those slots get the real dispatch pointer.
  auto mesa_gpa = reinterpret_cast<void* (*)(const char*)>(
      dlsym(megl, "eglGetProcAddress"));
  auto fill = [&](GlBridge& b, void* mh, const char* const* syms, int n) {
    b.donor_fs = 0;  // unused: forwarders resolve a per-thread donor via
                     // acl_gl_pick_donor
    int missing = 0;
    for (int i = 0; i < n; ++i) {
      b.fns[i] = dlsym(mh, syms[i]);
      if (b.fns[i] == nullptr && mesa_gpa != nullptr)
        b.fns[i] = reinterpret_cast<void*>(
            mesa_gpa(syms[i]));  // extension: resolve via eglGetProcAddress
      if (b.fns[i] == nullptr)
        ++missing;
    }
    return missing;
  };
  static GlBridge egl_b{}, gles_b{};
  const int em = fill(egl_b, megl, kEglForwardSyms, kEglSymCount);
  const int gm = fill(gles_b, mgles, kGlesForwardSyms, kGlesSymCount);

  // Publish the donor pool into libEGL.so (where acl_gl_pick_donor + the pool
  // live) and grab pick_donor's address for the JIT stubs. Written before the
  // bridge is wired, so it is ready before any GL call can reach a forwarder.
  {
    std::string err;
    void* he = rt->load((std::string(sysroot) + "/libEGL.so").c_str(), &err);
    if (he != nullptr) {
      g_gl_pick_donor = rt->symbol(he, "acl_gl_pick_donor");
      g_gl_donor_map = static_cast<const std::uintptr_t*>(
          rt->symbol(he, "acl_gl_donor_map"));
#if defined(__aarch64__)
      g_gl_call_x15 = rt->symbol(he, "acl_gl_call_x15");
#endif
      if (auto* pool = static_cast<std::uintptr_t*>(
              rt->symbol(he, "acl_gl_donor_pool"))) {
        for (int i = 0; i < kGlDonorPool; ++i)
          pool[i] = g_gl_donor_pool[i].load(std::memory_order_acquire);
      }
    }
    if (g_gl_pick_donor == nullptr)
      log::w(kTag, "GL forward: libEGL.so acl_gl_pick_donor not found ({})",
             err);
  }

  // Redirect the eglGetProcAddress slot to acl_egl_get_proc_address, which
  // wraps the pointers Mesa returns so the app can call them directly (see
  // above). Keep Mesa's real one for it to delegate to.
  g_mesa_egl_gpa = reinterpret_cast<void* (*)(const char*)>(
      dlsym(megl, "eglGetProcAddress"));
  for (int i = 0; i < kEglSymCount; ++i) {
    if (std::strcmp(kEglForwardSyms[i], "eglGetProcAddress") == 0)
      egl_b.fns[i] = reinterpret_cast<void*>(&acl_egl_get_proc_address);
    // The engine calls eglCreateImageKHR DIRECTLY (linked, not via
    // eglGetProcAddress) to import an AHardwareBuffer as
    // EGL_NATIVE_BUFFER_ANDROID, which host Mesa rejects. Route the direct slot
    // through the same M2 shim (translates to EGL_LINUX_DMA_BUF_EXT); it
    // forwards other targets to Mesa.
    else if (std::strcmp(kEglForwardSyms[i], "eglCreateImageKHR") == 0)
      egl_b.fns[i] = reinterpret_cast<void*>(&acl_egl_create_image_khr);
    // Displays counted as Android counts them (see above).
    else if (std::strcmp(kEglForwardSyms[i], "eglInitialize") == 0 &&
             egl_b.fns[i] != nullptr) {
      g_mesa_egl_initialize =
          reinterpret_cast<decltype(g_mesa_egl_initialize)>(egl_b.fns[i]);
      egl_b.fns[i] = reinterpret_cast<void*>(&acl_egl_initialize);
    } else if (std::strcmp(kEglForwardSyms[i], "eglTerminate") == 0 &&
               egl_b.fns[i] != nullptr) {
      g_mesa_egl_terminate =
          reinterpret_cast<decltype(g_mesa_egl_terminate)>(egl_b.fns[i]);
      egl_b.fns[i] = reinterpret_cast<void*>(&acl_egl_terminate);
    }
    // A refused context is logged with what was asked for (see above).
    else if (std::strcmp(kEglForwardSyms[i], "eglCreateContext") == 0 &&
             egl_b.fns[i] != nullptr) {
      g_mesa_egl_create_context =
          reinterpret_cast<decltype(g_mesa_egl_create_context)>(egl_b.fns[i]);
      g_mesa_egl_get_error =
          reinterpret_cast<int (*)()>(dlsym(megl, "eglGetError"));
      egl_b.fns[i] = reinterpret_cast<void*>(&acl_egl_create_context);
    }
  }

  // Phase 3: if the runtime supplied GL-session hooks, back the app's native
  // EGL with a4l's device — eglGetDisplay -> a4l's EGLDisplay,
  // eglCreateWindowSurface -> a4l's wl_surface. Otherwise these slots stay
  // pointed at host Mesa (the headless-probe path, which opens its own Wayland
  // connection).
  if (g_native_gl_hooks.get_display != nullptr) {
    for (int i = 0; i < kEglSymCount; ++i) {
      if (std::strcmp(kEglForwardSyms[i], "eglGetDisplay") == 0)
        egl_b.fns[i] = reinterpret_cast<void*>(&acl_native_egl_get_display);
      else if (std::strcmp(kEglForwardSyms[i], "eglCreateWindowSurface") == 0)
        egl_b.fns[i] =
            reinterpret_cast<void*>(&acl_native_egl_create_window_surface);
      // Intercept native eglSwapBuffers to read back + feed SurfaceTexture
      // producers (Telegram's native intro renderer). Save Mesa's real fn so
      // the shim forwards non-producer surfaces.
      else if (std::strcmp(kEglForwardSyms[i], "eglSwapBuffers") == 0) {
        g_mesa_egl_swap = egl_b.fns[i];
        egl_b.fns[i] = reinterpret_cast<void*>(&acl_native_egl_swap_buffers);
      }
      // Offscreen surfaces on a display with no pbuffer configs (a --split
      // child's gbm display). Both shims forward to Mesa unless the runtime
      // says the display is one.
      else if (std::strcmp(kEglForwardSyms[i], "eglChooseConfig") == 0) {
        g_mesa_egl_choose_config = egl_b.fns[i];
        egl_b.fns[i] = reinterpret_cast<void*>(&acl_native_egl_choose_config);
      } else if (std::strcmp(kEglForwardSyms[i], "eglCreatePbufferSurface") ==
                 0) {
        g_mesa_egl_create_pbuffer = egl_b.fns[i];
        egl_b.fns[i] =
            reinterpret_cast<void*>(&acl_native_egl_create_pbuffer_surface);
      } else if (std::strcmp(kEglForwardSyms[i], "eglDestroySurface") == 0) {
        g_mesa_egl_destroy_surface = egl_b.fns[i];
        egl_b.fns[i] = reinterpret_cast<void*>(&acl_native_egl_destroy_surface);
      } else if (std::strcmp(kEglForwardSyms[i], "eglGetConfigAttrib") == 0) {
        g_mesa_egl_get_config_attrib = egl_b.fns[i];
        egl_b.fns[i] =
            reinterpret_cast<void*>(&acl_native_egl_get_config_attrib);
      } else if (std::strcmp(kEglForwardSyms[i], "eglQueryString") == 0) {
        g_mesa_egl_query_string = egl_b.fns[i];
        egl_b.fns[i] = reinterpret_cast<void*>(&acl_native_egl_query_string);
      }
    }
    // Let ANativeWindow_getWidth/Height (in the loaded libandroid.so) report
    // the live session size. The callback is captureless and TLS-free, safe to
    // invoke from libandroid under bionic %fs.
    if (g_native_gl_hooks.window_size != nullptr) {
      std::string err;
      // global=true: put libandroid's AHardwareBuffer_*/ANativeWindow_* symbols
      // in bionic's global group so Chromium's AHardwareBuffer compat shim
      // (dlsym on dlopen(nullptr)) finds them.
      void* h = rt->load((std::string(sysroot) + "/libandroid.so").c_str(),
                         &err, /*global=*/true);
      if (h != nullptr) {
        if (void** s = static_cast<void**>(rt->symbol(h, "acl_anw_size_hook")))
          *s = reinterpret_cast<void*>(g_native_gl_hooks.window_size);
        if (void** u = static_cast<void**>(rt->symbol(h, "acl_anw_size_user")))
          *u = g_native_gl_hooks.user;
        if (void** o =
                static_cast<void**>(rt->symbol(h, "acl_anw_one_size_hook")))
          *o = reinterpret_cast<void*>(&acl_anw_one_size_tramp);
      }
    }
  }

  auto wire = [&](const char* lib, const char* sym, GlBridge* b) -> bool {
    std::string err, path = std::string(sysroot) + "/" + lib;
    void* h =
        rt->load(path.c_str(),
                 &err);  // already loaded as a libflutter dep -> same handle
    if (h == nullptr) {
      log::w(kTag, "GL forward: {} not loaded ({})", lib, err);
      return false;
    }
    void** slot = static_cast<void**>(rt->symbol(h, sym));
    if (slot == nullptr) {
      log::w(kTag, "GL forward: {} missing {}", lib, sym);
      return false;
    }
    *slot = b;
    return true;
  };
  if (run_has_no_window()) {
    std::string err;
    void* h =
        rt->load((std::string(sysroot) + "/libacl_sysprops.so").c_str(), &err);
    if (int* f = h != nullptr
                     ? static_cast<int*>(rt->symbol(h, "acl_no_native_fence"))
                     : nullptr)
      *f = 1;
  }
  g_egl_bridge_fns = egl_b.fns;
  const bool e = wire("libEGL.so", "acl_gl_egl_bridge", &egl_b);
  const bool g = wire("libGLESv2.so", "acl_gl_gles_bridge", &gles_b);
  // libGLESv3.so and libGLESv1_CM.so are the same forwarder under the other
  // names an app library links, each with a bridge slot of its own. A library
  // that links one of them and not libGLESv2.so calls through that copy
  // (Rive's renderer links libGLESv3.so). With its slot left empty, its first
  // GL call read a function pointer from address zero.
  for (const char* also : {"libGLESv3.so", "libGLESv1_CM.so"}) {
    if (::access((std::string(sysroot) + "/" + also).c_str(), R_OK) == 0)
      wire(also, "acl_gl_gles_bridge", &gles_b);
  }
  log::i(kTag,
         "GL forwarders wired: EGL {}/{} GLES {}/{} donor-pool={} pick={} "
         "(egl={} gles={})",
         kEglSymCount - em, kEglSymCount, kGlesSymCount - gm, kGlesSymCount,
         npub, g_gl_pick_donor != nullptr, e, g);

  // Vulkan forwarder: the staged bionic libvulkan.so forwards
  // vkGetInstanceProcAddr to acl_vk_get_instance_proc_addr (bridge fns[0]),
  // which relays to host Mesa's libvulkan — the SAME one graphics_jni's
  // gpu_dmabuf.cpp creates the present VkInstance/device with, so Chromium's
  // WebView Vulkan functor shares one loader and the handles are compatible.
  // Wired only when the forwarder was staged (ACL_WEBVIEW_VULKAN): the
  // libvulkan.so staged otherwise has no bridge, and makes no instance. Uses
  // the SAME donor pool as GL.
  {
    void* mvk = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (mvk == nullptr)
      mvk = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (mvk != nullptr)
      g_mesa_vk_gipa = reinterpret_cast<void* (*)(void*, const char*)>(
          dlsym(mvk, "vkGetInstanceProcAddr"));
    static GlBridge vk_b{};
    vk_b.fns[0] = reinterpret_cast<void*>(&acl_vk_get_instance_proc_addr);
    std::string verr, vpath = std::string(sysroot) + "/libvulkan.so";
    if (void* vh = rt->load(vpath.c_str(), &verr)) {
      if (auto** slot = static_cast<void**>(rt->symbol(vh, "acl_vk_bridge"))) {
        *slot = &vk_b;
        log::i(kTag, "Vulkan forwarder wired (host vkGetInstanceProcAddr={})",
               reinterpret_cast<void*>(g_mesa_vk_gipa));
      }
    } else {
      log::i(kTag,
             "Vulkan forwarder: no staged libvulkan.so ({}) — GL/software mode",
             verr);
    }
  }
#else
  (void)rt;
#endif
}

// ACL_FAULT_DEBUG, for a fault in bionic code: the /proc/self/maps line that
// covers `a`, into `out` (no newline). Signal-safe: fixed buffers, raw reads.
// False if no line covers it.
bool fault_map_line(std::uintptr_t a,
                    char* out,
                    std::size_t cap,
                    std::size_t* len) {
  int fd = open("/proc/self/maps", O_RDONLY);
  if (fd < 0)
    return false;
  char m[4096];
  char line[512];
  std::size_t ll = 0;
  bool found = false;
  ssize_t r;
  while (!found && (r = read(fd, m, sizeof m)) > 0) {
    for (ssize_t i = 0; i < r && !found; ++i) {
      if (m[i] != '\n') {
        if (ll < sizeof line - 1)
          line[ll++] = m[i];
        continue;
      }
      std::uintptr_t lo = 0, hi = 0;
      std::size_t j = 0;
      auto rd = [&](std::uintptr_t& v) {
        for (v = 0; j < ll; ++j) {
          const char c = line[j];
          const int d = (c >= '0' && c <= '9')   ? c - '0'
                        : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                                                 : -1;
          if (d < 0)
            break;
          v = v * 16 + static_cast<std::uintptr_t>(d);
        }
      };
      rd(lo);
      if (j < ll && line[j] == '-') {
        ++j;
        rd(hi);
      }
      if (hi != 0 && a >= lo && a < hi) {
        const std::size_t n = ll < cap ? ll : cap;
        std::memcpy(out, line, n);
        *len = n;
        found = true;
      }
      ll = 0;
    }
  }
  close(fd);
  return found;
}

// ACL_FAULT_DEBUG: a fault whose pc is in a bionic library (the staged
// bionic libc, an app's .so) is reported however many of ART's own faults came
// first: the thread pointer and whose it is, the link register, and the frame
// pointer chain, each address with the mapping it is in. A bionic call reached
// without the thread pointer switch shows as glibc's pointer here, and the
// frames name who called it. ART's own null and suspend checks fault in its
// code, not bionic's, and are not reported.
void fault_frames(const ucontext_t* uc, std::uintptr_t cur) {
  if (uc == nullptr)
    return;
  static std::atomic<int> reported{0};
  char line[512];
  std::size_t len = 0;
  const std::uintptr_t pc = uc_pc(*uc);
  if (!fault_map_line(pc, line, sizeof line, &len))
    return;
  bool bionic = false;
  static const char kBionic[] = "/bionic/";
  for (std::size_t i = 0; i + sizeof kBionic - 1 <= len && !bionic; ++i)
    bionic = std::memcmp(line + i, kBionic, sizeof kBionic - 1) == 0;
  if (!bionic || reported.fetch_add(1) >= 4)
    return;
  auto put = [](const char* s) { (void)!write(2, s, std::strlen(s)); };
  auto put_hex = [](std::uintptr_t v) {
    char b[18] = {'0', 'x'};
    for (int i = 15; i >= 0; --i) {
      const int d = static_cast<int>((v >> (i * 4)) & 0xf);
      b[17 - i] = static_cast<char>(d < 10 ? '0' + d : 'a' + d - 10);
    }
    (void)!write(2, b, sizeof b);
  };
  auto put_where = [&](const char* what, std::uintptr_t a) {
    put("[acl.fault] ");
    put(what);
    put(" ");
    put_hex(a);
    std::size_t n = 0;
    if (fault_map_line(a, line, sizeof line, &n)) {
      put(" in ");
      (void)!write(2, line, n);
    }
    put("\n");
  };
  put("[acl.fault] in bionic code; thread pointer ");
  put_hex(cur);
  put(is_glibc_fs(cur) ? " is glibc's\n" : " is not glibc's\n");
  put_where("pc", pc);
#if defined(__aarch64__)
  const std::uintptr_t sp = uc->uc_mcontext.sp;
  std::uintptr_t fp = uc->uc_mcontext.regs[29];
  put_where("lr", uc->uc_mcontext.regs[30]);
#elif defined(__x86_64__)
  const std::uintptr_t sp =
      static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RSP]);
  std::uintptr_t fp =
      static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RBP]);
#else
  const std::uintptr_t sp = 0;
  std::uintptr_t fp = 0;
#endif
  // The frame records: each {previous fp, return address}, walked while they
  // stay on this stack (above sp, within 8 MiB) and move up it.
  for (int i = 0; i < 24; ++i) {
    if (fp < sp || fp - sp > (8u << 20) || (fp & 7) != 0)
      break;
    const auto* rec = reinterpret_cast<const std::uintptr_t*>(fp);
    put_where("ret", rec[1]);
    if (rec[0] <= fp)
      break;
    fp = rec[0];
  }
}

void acl_signal_trampoline(int sig, siginfo_t* info, void* uctx) {
  const std::uintptr_t cur = get_fs();
  // DIAG (ACL_FAULT_DEBUG): identify the faulting instruction's library — ART's
  // own backtrace fails when %fs is wrong, so this locates the fault (JIT/ART
  // vs a bionic app lib vs a4l) via a raw, signal-safe /proc/self/maps scan.
  // Bounded; no stdio/malloc. Env cached once (getenv is safe here).
  static const bool fault_dbg = std::getenv("ACL_FAULT_DEBUG") != nullptr;
  static std::atomic<int> fdbg{0};
  if (fault_dbg && (sig == SIGSEGV || sig == SIGBUS))
    fault_frames(static_cast<const ucontext_t*>(uctx), cur);
  if (fault_dbg && (sig == SIGSEGV || sig == SIGBUS) &&
      fdbg.fetch_add(1) < 64) {
    const auto* uc = static_cast<const ucontext_t*>(uctx);
    const std::uintptr_t rip = uc != nullptr ? uc_pc(*uc) : 0;
    auto hex = [](char* p, std::uintptr_t v) {  // 0x + 16 hex, returns end
      *p++ = '0';
      *p++ = 'x';
      for (int i = 15; i >= 0; --i) {
        int d = (v >> (i * 4)) & 0xf;
        *p++ = d < 10 ? '0' + d : 'a' + d - 10;
      }
      return p;
    };
    char hdr[96];
    char* q = hdr;
    const char* h0 = "[acl.fault] sig=";
    while (*h0)
      *q++ = *h0++;
    *q++ = '0' + sig / 10;
    *q++ = '0' + sig % 10;
    const char* h1 = " fs=";
    while (*h1)
      *q++ = *h1++;
    q = hex(q, cur);
    const char* h2 = " rip=";
    while (*h2)
      *q++ = *h2++;
    q = hex(q, rip);
    *q++ = '\n';
    write_stderr(hdr, static_cast<std::size_t>(q - hdr));
    // scan /proc/self/maps for the line whose range covers rip; write just that
    // line. Fixed buffers, no allocation (a std::string here could deadlock if
    // the fault is inside malloc).
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd >= 0) {
      char m[4096];
      char line[512];
      std::size_t ll = 0;
      ssize_t r;
      auto covers = [&]() {
        std::uintptr_t lo = 0, hi = 0;
        std::size_t i = 0;
        auto rd = [&](std::uintptr_t& out) {
          out = 0;
          for (; i < ll; ++i) {
            char c = line[i];
            int d = (c >= '0' && c <= '9')   ? c - '0'
                    : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                                             : -1;
            if (d < 0)
              break;
            out = out * 16 + d;
          }
        };
        rd(lo);
        if (i < ll && line[i] == '-') {
          ++i;
          rd(hi);
        }
        return hi != 0 && rip >= lo && rip < hi;
      };
      while ((r = read(fd, m, sizeof m)) > 0) {
        for (ssize_t i = 0; i < r; ++i) {
          if (m[i] == '\n') {
            if (covers()) {
              const char* p = "[acl.fault] map: ";
              write_stderr(p, 17);
              write_stderr(line, static_cast<std::size_t>(ll));
              write_stderr("\n", 1);
            }
            ll = 0;
          } else if (ll < sizeof line - 1) {
            line[ll++] = m[i];
          }
        }
      }
      close(fd);
    }
  }
  std::uintptr_t target =
      glibc_fs_for(cur);  // attached thread on its bionic %fs -> its glibc %fs
  if (target == 0 && !is_glibc_fs(cur)) {
    // Not a tracked bionic %fs, and NOT a glibc TCB => a bionic-spawned thread
    // ART never owned. Give it the null-ART %fs so ART's fault handler sees
    // Thread::Current()==null and declines (see g_null_art_fs). Crucially we
    // test is_glibc_fs(cur), not is_known_glibc_fs(cur): ART's own
    // worker/JIT/app threads (e.g. Telegram DispatchQueue) are glibc but never
    // crossed the bionic boundary, so they're absent from the pairing table.
    // Under -Xusejit those threads take implicit null-check SIGSEGVs in JIT
    // code; swapping their valid %fs to null-ART made ART's handler read a null
    // Thread and re-enter fatally ("HandleUnexpectedSignal reentered").
    // is_glibc_fs leaves their %fs alone so ART handles the implicit check.
    // When the donor isn't up yet, fall through.
    target = g_null_art_fs.load(std::memory_order_acquire);
  }
  const bool swap = target != 0 && target != cur;
  if (fault_dbg && (sig == SIGSEGV || sig == SIGBUS) && fdbg.load() <= 64) {
    // DIAG: the %fs decision for this fault — is the swap-to-null-ART firing on
    // an ART glibc thread?
    auto hx = [](char* p, std::uintptr_t v) {
      *p++ = '0';
      *p++ = 'x';
      for (int i = 15; i >= 0; --i) {
        int d = (v >> (i * 4)) & 0xf;
        *p++ = d < 10 ? '0' + d : 'a' + d - 10;
      }
      return p;
    };
    char b[256];
    char* q = b;
    const char* p0 = "[acl.fault] cur=";
    while (*p0)
      *q++ = *p0++;
    q = hx(q, cur);
    const char* p1 = " glibc_for=";
    while (*p1)
      *q++ = *p1++;
    q = hx(q, glibc_fs_for(cur));
    const char* p2 = " glibc_tcb=";
    while (*p2)
      *q++ = *p2++;
    *q++ = is_glibc_fs(cur) ? '1' : '0';
    const char* p3 = " target=";
    while (*p3)
      *q++ = *p3++;
    q = hx(q, target);
    const char* p4 = " swap=";
    while (*p4)
      *q++ = *p4++;
    *q++ = swap ? '1' : '0';
    *q++ = '\n';
    write_stderr(b, static_cast<std::size_t>(q - b));
  }
  if (swap)
    set_fs(target);
  const SavedSig s = (sig > 0 && sig <= 64) ? g_saved_sig[sig] : SavedSig{};
  if (s.handler != nullptr) {
    if ((s.flags & SA_SIGINFO) != 0)
      reinterpret_cast<void (*)(int, siginfo_t*, void*)>(s.handler)(sig, info,
                                                                    uctx);
    else
      reinterpret_cast<void (*)(int)>(s.handler)(sig);
  }
  if (swap)
    set_fs(cur);
}

// ── The stack dumper's signal ──────────────────────────────────────────────
// ART's thread dump (SIGQUIT) unwinds a thread it does not own, and the native
// frames of one it does, by signalling it: libbacktrace installs a handler for
// its thread signal, signals the thread, and takes the handler away again. On
// a thread that is in bionic code the handler, glibc code, ran under bionic's
// thread pointer: on arm64 the process died there (#653), on x86-64 the
// thread did not answer and the dump waited out each such thread in turn.
//
// The handler is there only while one thread is unwound, so it cannot be
// wrapped once as the others are. libbacktrace's own call to sigaction is
// pointed here instead: for the thread signal a4l's trampoline is installed,
// and it calls libbacktrace's handler under a glibc thread pointer.
// libbacktrace's THREAD_SIGNAL on a glibc host: SIGRTMIN, which is 34 there
// (glibc keeps 32 and 33 for itself).
int backtrace_signal() {
  return SIGRTMIN;
}

// A thread that keeps the signal blocked never runs the handler, and
// libbacktrace waits five seconds for each: the workers of a GPU driver, of
// GLib and of a tracer block every signal, and a dump with a dozen of them
// took over a minute. libbacktrace's tgkill is pointed here: such a thread is
// reported as not there, which it takes without waiting, and the dump says
// that thread's stack could not be read.
int backtrace_tgkill(int tgid, int tid, int sig) {
  if (sig == backtrace_signal() && sig >= 1 && sig <= 64) {
    char path[64];
    std::snprintf(path, sizeof path, "/proc/self/task/%d/status", tid);
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      char buf[2048];
      const ssize_t n = ::read(fd, buf, sizeof buf - 1);
      ::close(fd);
      if (n > 0) {
        buf[n] = '\0';
        if (const char* at = std::strstr(buf, "\nSigBlk:\t")) {
          const unsigned long long blocked = std::strtoull(at + 9, nullptr, 16);
          if ((blocked >> (sig - 1)) & 1ULL) {
            errno = ESRCH;
            return -1;
          }
        }
      }
    }
  }
  return static_cast<int>(::syscall(SYS_tgkill, tgid, tid, sig));
}

int backtrace_sigaction(int sig,
                        const struct sigaction* act,
                        struct sigaction* old) {
  if (sig != backtrace_signal() || sig > 64 || act == nullptr ||
      act->sa_handler == SIG_DFL || act->sa_handler == SIG_IGN)
    return ::sigaction(sig, act, old);
  g_saved_sig[sig].handler = (act->sa_flags & SA_SIGINFO) != 0
                                 ? reinterpret_cast<void*>(act->sa_sigaction)
                                 : reinterpret_cast<void*>(act->sa_handler);
  g_saved_sig[sig].flags = static_cast<unsigned long>(act->sa_flags);
  struct sigaction neu = *act;
  neu.sa_sigaction = &acl_signal_trampoline;
  neu.sa_flags |= SA_SIGINFO;
  return ::sigaction(sig, &neu, old);
}

struct ImportPatch {
  const char* library;  // the end of its path
  const char* symbol;
  void* to;
  int done = 0;
};

// Points one library's imports of a symbol at `to`: its GOT slots, through
// the relocations that fill them. The library is found by the end of its name.
int patch_import_cb(dl_phdr_info* info, std::size_t, void* arg) {
  auto* p = static_cast<ImportPatch*>(arg);
  const std::string_view name(info->dlpi_name != nullptr ? info->dlpi_name
                                                         : "");
  const std::string_view want(p->library);
  if (name.size() < want.size() ||
      name.substr(name.size() - want.size()) != want)
    return 0;
  const ElfW(Addr) base = info->dlpi_addr;
  const ElfW(Dyn)* dyn = nullptr;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
      dyn =
          reinterpret_cast<const ElfW(Dyn)*>(base + info->dlpi_phdr[i].p_vaddr);
  }
  if (dyn == nullptr)
    return 1;
  // glibc leaves these as addresses on x86-64 and AArch64; a value below the
  // load address is still an offset.
  const auto at = [base](ElfW(Addr) v) { return v < base ? base + v : v; };
  const ElfW(Sym)* symtab = nullptr;
  const char* strtab = nullptr;
  const ElfW(Rela) * rel[2] = {nullptr, nullptr};
  std::size_t rel_size[2] = {0, 0};
  for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; ++d) {
    switch (d->d_tag) {
      case DT_SYMTAB:
        symtab = reinterpret_cast<const ElfW(Sym)*>(at(d->d_un.d_ptr));
        break;
      case DT_STRTAB:
        strtab = reinterpret_cast<const char*>(at(d->d_un.d_ptr));
        break;
      case DT_JMPREL:
        rel[0] = reinterpret_cast<const ElfW(Rela)*>(at(d->d_un.d_ptr));
        break;
      case DT_PLTRELSZ:
        rel_size[0] = d->d_un.d_val;
        break;
      case DT_RELA:
        rel[1] = reinterpret_cast<const ElfW(Rela)*>(at(d->d_un.d_ptr));
        break;
      case DT_RELASZ:
        rel_size[1] = d->d_un.d_val;
        break;
      default:
        break;
    }
  }
  if (symtab == nullptr || strtab == nullptr)
    return 1;
#if defined(__x86_64__)
  const auto slot_type = [](unsigned long t) {
    return t == R_X86_64_JUMP_SLOT || t == R_X86_64_GLOB_DAT;
  };
#elif defined(__aarch64__)
  const auto slot_type = [](unsigned long t) {
    return t == R_AARCH64_JUMP_SLOT || t == R_AARCH64_GLOB_DAT;
  };
#else
  const auto slot_type = [](unsigned long) { return false; };
#endif
  const long page = ::sysconf(_SC_PAGESIZE);
  for (int t = 0; t < 2; ++t) {
    if (rel[t] == nullptr)
      continue;
    for (std::size_t i = 0; i < rel_size[t] / sizeof(ElfW(Rela)); ++i) {
      const ElfW(Rela) & r = rel[t][i];
      if (!slot_type(ELF64_R_TYPE(r.r_info)) ||
          std::strcmp(strtab + symtab[ELF64_R_SYM(r.r_info)].st_name,
                      p->symbol) != 0)
        continue;
      auto* slot = reinterpret_cast<void**>(base + r.r_offset);
      void* start =
          reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(slot) &
                                  ~static_cast<std::uintptr_t>(page - 1));
      // The slot is read-only once the library is bound (RELRO), and is left
      // so again.
      if (::mprotect(start, static_cast<std::size_t>(page),
                     PROT_READ | PROT_WRITE) != 0)
        continue;
      *slot = p->to;
      ::mprotect(start, static_cast<std::size_t>(page), PROT_READ);
      ++p->done;
    }
  }
  return 1;
}

void shim_backtrace_signal() {
  ImportPatch patch{"/libbacktrace.so", "sigaction",
                    reinterpret_cast<void*>(&backtrace_sigaction)};
  dl_iterate_phdr(patch_import_cb, &patch);
  ImportPatch kill{"/libbacktrace.so", "tgkill",
                   reinterpret_cast<void*>(&backtrace_tgkill)};
  dl_iterate_phdr(patch_import_cb, &kill);
  if (patch.done > 0)
    log::i(kTag, "the stack dumper's signal goes through the fs-shim");
  else
    log::w(kTag,
           "libbacktrace's sigaction was not found: a thread dump may "
           "not finish while app threads run native code (#653)");
}

// ── Handlers the app installs ─────────────────────────────────────────────
// A handler an app's library installs is bionic code, and the signal can come
// while the thread is in the host: in Java, or in a call the library made into
// a4l. The thread is on its glibc thread pointer then, and the handler's first
// use of errno read bionic's thread struct out of glibc's block, which has
// none: SIGSEGV at 0x300 on arm64 (Candy Crush Saga, which signals its own
// threads). So bionic's sigaction is a4l's: the kernel gets the function below,
// which calls the app's handler on the thread's bionic thread pointer.
struct GuestSigaction {  // bionic's struct sigaction, LP64
  int flags;
  void* handler;
  unsigned long mask;
  void (*restorer)(void);
};
struct GuestHandler {
  std::atomic<void*> handler{nullptr};
  std::atomic<int> flags{0};
};
GuestHandler g_guest_sig[65];  // indexed by signo (1..64)
int* (*g_bionic_errno)() = nullptr;
// bionic's sigaction goes through guest_sigaction.
std::atomic<bool> g_guest_sigaction_taken{false};
std::atomic<bool> g_keep_faults{true};  // unless ACL_NO_CRASHPAD_SHIM_KEEPER
// For a thread bionic has never seen: the thread pointer of a parked thread
// that is attached and runs nothing. The handler has an errno and a
// pthread_self, though not ones of its own thread. bionic keeps gettid()'s
// answer in the struct, so it is set for the time of the handler; where two
// such threads are in a handler at once, the second has the first's.
std::atomic<std::uintptr_t> g_guest_signal_fs{0};
std::atomic<bool> g_guest_signal_lent{false};

// Of the thread whose thread pointer `bionic_fs` is; null without the offsets.
pid_t* bionic_tid_at(std::uintptr_t bionic_fs) {
#if ACL_BIONIC_OFFSETS_AVAILABLE
  auto* thr = static_cast<char*>(
      reinterpret_cast<void**>(bionic_fs)[ACL_BIONIC_TLS_SLOT_THREAD_ID_]);
  return thr != nullptr
             ? reinterpret_cast<pid_t*>(thr + ACL_BIONIC_OFF_PTHREAD_TID)
             : nullptr;
#else
  (void)bionic_fs;
  return nullptr;
#endif
}

void* guest_signal_donor(void* rt) {
  std::string why;
  const std::uintptr_t fs =
      static_cast<BionicRuntime*>(rt)->attach_current_thread(&why);
  if (fs == 0)
    log::w(kTag, "app signal handlers on host threads: {}", why);
  // 1: there is none, and nobody waits for it.
  g_guest_signal_fs.store(fs != 0 ? fs : 1, std::memory_order_release);
  for (;;)
    pause();  // for the life of the process: it lends its thread struct
  return nullptr;
}

void guest_signal_trampoline(int sig, siginfo_t* info, void* uctx) {
  if (sig < 1 || sig > 64)
    return;
  void* const handler =
      g_guest_sig[sig].handler.load(std::memory_order_acquire);
  if (handler == nullptr)
    return;  // taken away as the signal came
  const std::uintptr_t cur = get_fs();
  std::uintptr_t target = 0;
  pid_t* lent_tid = nullptr;
  pid_t own_tid = 0;
  if (is_glibc_fs(cur)) {
    target = bionic_fs_for(cur);
    if (target == 0) {
      target = g_guest_signal_fs.load(std::memory_order_acquire);
      if (target > 1 &&
          !g_guest_signal_lent.exchange(true, std::memory_order_acq_rel)) {
        lent_tid = bionic_tid_at(target);
        if (lent_tid != nullptr) {
          own_tid = *lent_tid;
          // Still on glibc's thread pointer, and gettid does not fail.
          *lent_tid = static_cast<pid_t>(::syscall(SYS_gettid));
        } else {
          g_guest_signal_lent.store(false, std::memory_order_release);
        }
      }
    }
  }
  const bool swap = target > 1;
  if (swap)
    set_fs(target);
  if ((g_guest_sig[sig].flags.load(std::memory_order_acquire) & SA_SIGINFO) !=
      0)
    reinterpret_cast<void (*)(int, siginfo_t*, void*)>(handler)(sig, info,
                                                                uctx);
  else
    reinterpret_cast<void (*)(int)>(handler)(sig);
  if (swap)
    set_fs(cur);
  if (lent_tid != nullptr) {
    *lent_tid = own_tid;
    g_guest_signal_lent.store(false, std::memory_order_release);
  }
}

// The system call itself. glibc's syscall() puts an error in glibc's errno,
// and the caller is on bionic's thread pointer.
long guest_rt_sigaction(int sig, const KSigaction* act, KSigaction* old) {
#if defined(__x86_64__)
  long ret = SYS_rt_sigaction;
  register unsigned long size asm("r10") = sizeof(unsigned long);
  asm volatile("syscall"
               : "+a"(ret)
               : "D"(static_cast<long>(sig)), "S"(act), "d"(old), "r"(size)
               : "rcx", "r11", "memory");
  return ret;
#else
  register long x0 asm("x0") = sig;
  register const void* x1 asm("x1") = act;
  register void* x2 asm("x2") = old;
  register unsigned long x3 asm("x3") = sizeof(unsigned long);
  register long x8 asm("x8") = SYS_rt_sigaction;
  asm volatile("svc #0"
               : "+r"(x0)
               : "r"(x1), "r"(x2), "r"(x3), "r"(x8)
               : "memory");
  return x0;
#endif
}

#if defined(__x86_64__)
// How a handler returns on x86-64, where the kernel leaves it to the caller.
extern "C" __attribute__((visibility("hidden"))) void acl_ndk_restore_rt();
asm(".pushsection .text\n"
    ".globl acl_ndk_restore_rt\n"
    ".hidden acl_ndk_restore_rt\n"
    ".type acl_ndk_restore_rt, @function\n"
    "acl_ndk_restore_rt:\n"
    "  mov $15, %rax\n"
    "  syscall\n"
    ".size acl_ndk_restore_rt, .-acl_ndk_restore_rt\n"
    ".popsection\n");
#endif

// bionic's sigaction() and sigaction64(), which are one function on LP64 and
// what its signal() and the others go through. Runs as bionic code: no call
// into glibc that has an errno.
int guest_sigaction(int sig, const GuestSigaction* act, GuestSigaction* old) {
#if defined(__x86_64__)
  constexpr unsigned long kRestorer = 0x04000000;  // SA_RESTORER
#endif
  void* const tramp = reinterpret_cast<void*>(&guest_signal_trampoline);
  const bool ours = sig >= 1 && sig <= 64;
  const bool wrap =
      ours && act != nullptr && act->handler != nullptr &&
      act->handler != reinterpret_cast<void*>(1) &&  // SIG_IGN
      act->handler != tramp &&
      // a4l's for ART, given back by an app that kept it as the
      // handler there was: it is host code and stays as it is.
      act->handler != reinterpret_cast<void*>(&acl_signal_trampoline);
  // The faults ART recovers from stay a4l's: an app's handler for one, a crash
  // reporter's, would end the app at a null check in Java. The app is told it
  // is installed, and the kernel is not (see reassert_fault_shims, which took
  // such a handler away again).
  if (wrap && g_keep_faults.load(std::memory_order_acquire) &&
      (sig == SIGSEGV || sig == SIGBUS) && g_saved_sig[sig].handler != nullptr)
    return guest_sigaction(sig, nullptr, old);
  void* was = nullptr;
  int was_flags = 0;
  if (ours) {
    was = g_guest_sig[sig].handler.load(std::memory_order_acquire);
    was_flags = g_guest_sig[sig].flags.load(std::memory_order_acquire);
  }
  KSigaction neu{}, prev{};
  if (act != nullptr) {
    neu.handler = act->handler;
    neu.flags = static_cast<unsigned int>(act->flags);
    neu.mask = act->mask;
    neu.restorer = act->restorer;
#if defined(__x86_64__)
    if ((neu.flags & kRestorer) == 0) {
      neu.flags |= kRestorer;
      neu.restorer = &acl_ndk_restore_rt;
    }
#endif
  }
  if (wrap) {
    // Before the kernel has it: a signal can come at once.
    g_guest_sig[sig].flags.store(act->flags, std::memory_order_release);
    g_guest_sig[sig].handler.store(act->handler, std::memory_order_release);
    neu.handler = tramp;
    neu.flags |= SA_SIGINFO;
  }
  const long ret =
      guest_rt_sigaction(sig, act != nullptr ? &neu : nullptr, &prev);
  if (ret < 0) {
    if (wrap) {
      g_guest_sig[sig].handler.store(was, std::memory_order_release);
      g_guest_sig[sig].flags.store(was_flags, std::memory_order_release);
    }
    if (g_bionic_errno != nullptr)
      *g_bionic_errno() = static_cast<int>(-ret);
    return -1;
  }
  if (old != nullptr) {
    old->handler = prev.handler;
    old->flags = static_cast<int>(prev.flags);
    old->mask = prev.mask;
    old->restorer = prev.restorer;
    if (prev.handler == tramp) {
      old->handler = was;
      if ((was_flags & SA_SIGINFO) == 0)
        old->flags &= ~SA_SIGINFO;
    }
#if defined(__x86_64__)
    if (prev.restorer == &acl_ndk_restore_rt) {
      old->flags &= ~static_cast<int>(kRestorer);
      old->restorer = nullptr;
    }
#endif
  }
  return 0;
}

// Points the entry of bionic's `at` to `to`, in this process's memory.
bool redirect_function(void* at, void* to) {
#if defined(__x86_64__)
  // movabs $to, %r11; jmp *%r11
  unsigned char code[13] = {0x49, 0xBB, 0, 0,    0,    0,   0,
                            0,    0,    0, 0x41, 0xFF, 0xE3};
  std::memcpy(code + 2, &to, sizeof to);
#else
  // movz x16; movk x16, lsl #16; movk x16, lsl #32; br x16. The address is in
  // the instructions and not read from beside them: a library of the app that
  // patches the same function (Facebook's crash reporter does) runs a copy of
  // these four from a page of its own.
  const auto target = reinterpret_cast<std::uintptr_t>(to);
  if (target >> 48 != 0)
    return false;
  const auto part = [target](int shift) {
    return static_cast<std::uint32_t>(target >> shift & 0xFFFF) << 5 | 16;
  };
  const std::uint32_t code[4] = {0xD2800000 | part(0), 0xF2A00000 | part(16),
                                 0xF2C00000 | part(32), 0xD61F0200};
#endif
  const auto addr = reinterpret_cast<std::uintptr_t>(at);
  const std::uintptr_t page = boot_page_down(addr);
  const std::size_t span = boot_page_up(addr + sizeof code) - page;
  // Writable and executable at once: another function of the page may be
  // running on another thread.
  if (::mprotect(reinterpret_cast<void*>(page), span,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
    return false;
  std::memcpy(at, code, sizeof code);
  ::mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_EXEC);
  __builtin___clear_cache(static_cast<char*>(at),
                          static_cast<char*>(at) + sizeof code);
  return true;
}

// Once, as bionic starts and before any library of the app is loaded.
void take_guest_sigaction(BionicRuntime& rt, void* libc) {
  g_keep_faults.store(std::getenv("ACL_NO_CRASHPAD_SHIM_KEEPER") == nullptr,
                      std::memory_order_release);
  void* const at = libc != nullptr ? rt.symbol(libc, "sigaction") : nullptr;
  g_bionic_errno = reinterpret_cast<int* (*)()>(
      libc != nullptr ? rt.symbol(libc, "__errno") : nullptr);
  if (at == nullptr || g_bionic_errno == nullptr ||
      !redirect_function(at, reinterpret_cast<void*>(&guest_sigaction))) {
    log::w(kTag,
           "bionic's sigaction not taken over: a signal handler of the app may "
           "crash on a thread that is in Java or in a4l");
    return;
  }
  g_guest_sigaction_taken.store(true, std::memory_order_release);
  pthread_t t;
  if (pthread_create(&t, nullptr, guest_signal_donor, &rt) != 0)
    return;
  pthread_detach(t);
  for (int i = 0;
       i < 10000 && g_guest_signal_fs.load(std::memory_order_acquire) == 0; ++i)
    usleep(100);
}

// Wrap the kernel handlers ART/libsigchain installed for the fault + management
// signals. Idempotent; runs once (on the first bionic lib load, when ART is
// fully up). SIG_DFL/SIG_IGN are left alone — they touch no glibc TLS.
void install_signal_shims() {
  if (g_shims_installed.exchange(true))
    return;
  ensure_null_art_fs();  // the shim needs the null-ART %fs ready before any
                         // bionic-thread signal
  static const int sigs[] = {SIGSEGV, SIGBUS,  SIGFPE,  SIGILL,
                             SIGTRAP, SIGABRT, SIGQUIT, SIGSYS};
  int wrapped = 0;
  for (const int sig : sigs) {
    KSigaction old{};
    if (raw_rt_sigaction(sig, nullptr, &old) != 0)
      continue;
    if (old.handler == nullptr || old.handler == reinterpret_cast<void*>(1))
      continue;  // SIG_DFL/IGN
    if (old.handler == reinterpret_cast<void*>(&acl_signal_trampoline))
      continue;  // already
    g_saved_sig[sig].handler = old.handler;
    g_saved_sig[sig].flags = old.flags;
    KSigaction neu = old;  // keep the kernel restorer + mask + flags
    neu.handler = reinterpret_cast<void*>(&acl_signal_trampoline);
    neu.flags |= SA_SIGINFO;  // our trampoline is a 3-arg sigaction
    if (raw_rt_sigaction(sig, &neu, nullptr) == 0)
      ++wrapped;
  }
  log::i(kTag, "signal fs-shim installed over {} ART handler(s)", wrapped);
  shim_backtrace_signal();
}

// ── crashpad shim-keeper (WebView)
// ───────────────────────────────────────────────────────────── Chromium's
// crashpad installs its OWN SIGSEGV/SIGBUS/… handlers during WebView
// GPU-process init, DISPLACING acl_signal_trampoline. A fault that ART would
// recover (a JIT implicit null-check on an ART/JIT thread — the exact
// %fs-boundary case the shim exists for) then lands on crashpad instead, which
// treats it as a crash and _exit()s the process. The app dies silently mid-init
// — no core (crashpad consumed the signal), no a4l fault log (the shim was
// displaced). Empirically this is the openmaps "stall": without an incidental
// background poker it renders ~0 frames; with one it renders thousands (the
// ACL_WV_FAULT_CATCH correlation). Re-assert a4l's trampoline over any handler
// crashpad stole, chaining to ART's ORIGINAL handler (g_saved_sig, captured
// before crashpad existed) — never to crashpad's. Leaves g_saved_sig untouched
// so the chain target stays ART's. Returns how many taken back.
int reassert_fault_shims() {
  if (!g_shims_installed.load(std::memory_order_acquire))
    return 0;
  // ONLY the memory-fault signals ART recovers (implicit null-checks).
  // Deliberately NOT SIGTRAP/ SIGILL/SIGFPE/SIGABRT: chromium/v8 use SIGTRAP
  // (breakpoints/traps) and SIGABRT (CHECK) for their own control flow, and
  // stealing those back to ART's handler breaks chromium (observed: onCreate
  // failures). SIGSEGV/SIGBUS are the ones crashpad turns fatal that ART would
  // otherwise recover.
  static const int sigs[] = {SIGSEGV, SIGBUS};
  int retaken = 0;
  for (const int sig : sigs) {
    if (g_saved_sig[sig].handler == nullptr)
      continue;  // a4l never wrapped this one
    KSigaction cur{};
    if (raw_rt_sigaction(sig, nullptr, &cur) != 0)
      continue;
    if (cur.handler == reinterpret_cast<void*>(&acl_signal_trampoline))
      continue;  // still ours
    if (cur.handler == nullptr || cur.handler == reinterpret_cast<void*>(1))
      continue;  // DFL/IGN — leave
    KSigaction neu =
        cur;  // keep crashpad's valid kernel restorer/mask/altstack
    neu.handler = reinterpret_cast<void*>(&acl_signal_trampoline);
    neu.flags |= SA_SIGINFO;  // our trampoline is a 3-arg sigaction
    if (raw_rt_sigaction(sig, &neu, nullptr) == 0)
      ++retaken;
  }
  return retaken;
}
std::atomic<bool> g_crashpad_keeper_armed{false};
void* crashpad_shim_keeper(void*) {
  // Re-assert a4l's handlers over whatever a crash reporter installs. A normal
  // thread (not a signal handler), so log and syscalls here are fine.
  // Every 10 ms for the first minute, when a library's init installs its
  // handlers (the cadence of the ACL_WV_FAULT_CATCH poker), then every 100 ms
  // for as long as the process runs: a crash reporter installs its handlers
  // again when it opens a new session, long after start.
  //
  // Where bionic's sigaction is a4l's, a library's handler does not get that
  // far (guest_sigaction). What is left is one that makes the system call
  // itself as it starts: looked for in the first minute, and then no more. The
  // look every 100 ms woke each app that has native code ten times a second
  // for as long as it ran, in the background too.
  const bool taken = g_guest_sigaction_taken.load(std::memory_order_acquire);
  int announced = 0;
  for (std::uint64_t i = 0;; ++i) {
    const int n = reassert_fault_shims();
    if (n > 0 && announced < 4) {
      ++announced;
      log::i(kTag,
             "shim-keeper: took back {} fault handler(s) an app library "
             "installed over a4l's",
             n);
    }
    if (taken && i >= 600)
      return nullptr;
    usleep(!taken && i < 6000 ? 10000 : 100000);
  }
  return nullptr;
}
// Arm the keeper when the first app library loads. Any of them may install
// fault handlers of its own with bionic's sigaction, over a4l's: the chromium
// WebView's crashpad does, and so do the crash reporters apps ship
// (Crashlytics, Sentry, Breakpad). There is no telling from a library's name.
// On by default; opt out with ACL_NO_CRASHPAD_SHIM_KEEPER.
void maybe_install_crashpad_shim_keeper(const char* lib) {
  if (lib == nullptr)
    return;
  if (std::getenv("ACL_NO_CRASHPAD_SHIM_KEEPER") != nullptr)
    return;
  if (g_crashpad_keeper_armed.exchange(true))
    return;  // one keeper, not one per (re)load
  pthread_t t;
  if (pthread_create(&t, nullptr, crashpad_shim_keeper, nullptr) == 0) {
    pthread_detach(t);
    log::i(kTag,
           "shim-keeper armed (keeping a4l's fault handlers over any an app "
           "library installs)");
  }
}

// ── Scoped, opt-in WebView fault interceptor (ACL_WV_FAULT_CATCH)
// ────────────────────────────── Chromium's crashpad installs its OWN
// SIGSEGV/SIGBUS handler during GPU-process init — AFTER a4l's %fs shim — so
// the kernel calls crashpad first for a chromium GPU-thread fault, a4l's
// ACL_FAULT_DEBUG never sees it, and crashpad itself faults while handling (the
// core's top frame is crashpad, hiding the original PC). When
// ACL_WV_FAULT_CATCH is set, a bounded background thread repeatedly re-installs
// this diagnostic handler over SIGSEGV/SIGBUS so it wins the race against
// crashpad's install. It acts ONLY on a fault whose PC lies in a chromium/GPU
// library (webview/chromium/vulkan/radeon/mesa/GL/EGL): it logs the PC +
// covering /proc/self/maps line (signal-safe, no TLS/malloc/stdio), then
// restores SIG_DFL and returns so the OS cores at the ORIGINAL faulting
// instruction — symbolize the offset against
// out/webview-x64/lib.unstripped/libwebviewchromium.so. Any OTHER fault
// (ART/JIT implicit null-check, app libs) is delegated verbatim to
// acl_signal_trampoline, so the JIT %fs default path is UNTOUCHED.
std::atomic<bool> g_wv_caught{false};
void acl_wv_fault_catch(int sig, siginfo_t* info, void* uctx) {
  const auto* uc = static_cast<const ucontext_t*>(uctx);
  const std::uintptr_t rip = uc != nullptr ? uc_pc(*uc) : 0;
  // Scan /proc/self/maps for the line covering rip; capture it and decide if
  // it's a chromium/GPU lib.
  char covline[512];
  std::size_t covlen = 0;
  bool is_target = false;
  int fd = open("/proc/self/maps", O_RDONLY);
  if (fd >= 0) {
    char m[4096], line[512];
    std::size_t ll = 0;
    ssize_t r;
    auto covers = [&]() {
      std::uintptr_t lo = 0, hi = 0;
      std::size_t i = 0;
      auto rd = [&](std::uintptr_t& out) {
        out = 0;
        for (; i < ll; ++i) {
          char c = line[i];
          int d = (c >= '0' && c <= '9')   ? c - '0'
                  : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                                           : -1;
          if (d < 0)
            break;
          out = out * 16 + d;
        }
      };
      rd(lo);
      if (i < ll && line[i] == '-') {
        ++i;
        rd(hi);
      }
      return hi != 0 && rip >= lo && rip < hi;
    };
    while ((r = read(fd, m, sizeof m)) > 0) {
      for (ssize_t i = 0; i < r && !is_target; ++i) {
        if (m[i] == '\n') {
          if (covers()) {
            covlen = ll < sizeof covline ? ll : sizeof covline;
            for (std::size_t k = 0; k < covlen; ++k)
              covline[k] = line[k];
          }
          ll = 0;
        } else if (ll < sizeof line - 1) {
          line[ll++] = m[i];
        }
      }
      if (covlen)
        break;
    }
    close(fd);
  }
  // substring test on the covering map line (signal-safe, no libc str fns
  // needed)
  auto contains = [&](const char* n) {
    for (std::size_t i = 0; i < covlen; ++i) {
      std::size_t j = 0;
      while (n[j] && i + j < covlen && covline[i + j] == n[j])
        ++j;
      if (!n[j])
        return true;
    }
    return false;
  };
  is_target = contains("chromium") || contains("webview") ||
              contains("vulkan") || contains("radeon") || contains("radv") ||
              contains("gallium") || contains("libGL") || contains("libEGL") ||
              contains("dri") || contains("mesa") ||
              contains("libacl_graphics");
  if (!is_target) {
    acl_signal_trampoline(sig, info, uctx);
    return;
  }  // ART/app fault: default path
  // Our target: log PC + covering map, then SIG_DFL + return -> clean core at
  // the ORIGINAL fault.
  g_wv_caught.store(true, std::memory_order_release);
  auto hex = [](char* p, std::uintptr_t v) {
    *p++ = '0';
    *p++ = 'x';
    for (int i = 15; i >= 0; --i) {
      int d = (v >> (i * 4)) & 0xf;
      *p++ = d < 10 ? '0' + d : 'a' + d - 10;
    }
    return p;
  };
  char hdr[96];
  char* q = hdr;
  const char* h0 = "[acl.wvfault] sig=";
  while (*h0)
    *q++ = *h0++;
  *q++ = '0' + sig / 10;
  *q++ = '0' + sig % 10;
  const char* h1 = " rip=";
  while (*h1)
    *q++ = *h1++;
  q = hex(q, rip);
  *q++ = '\n';
  write_stderr(hdr, static_cast<std::size_t>(q - hdr));
  const char* mp = "[acl.wvfault] map: ";
  write_stderr(mp, 19);
  write_stderr(covline, static_cast<std::size_t>(covlen));
  write_stderr("\n", 1);
  KSigaction dfl{};
  raw_rt_sigaction(sig, nullptr, &dfl);
  dfl.handler = nullptr;  // SIG_DFL — keep the kernel restorer/mask/flags so
                          // x86_64 sigreturn is valid
  raw_rt_sigaction(sig, &dfl, nullptr);
}
void* wv_fault_catch_installer(void*) {
  for (int i = 0; i < 3000 && !g_wv_caught.load(std::memory_order_acquire);
       ++i) {  // ~30s, 10ms cadence
    for (int sig : {SIGSEGV, SIGBUS}) {
      KSigaction cur{};
      if (raw_rt_sigaction(sig, nullptr, &cur) != 0)
        continue;
      if (cur.handler == reinterpret_cast<void*>(&acl_wv_fault_catch))
        continue;  // already ours
      KSigaction neu = cur;
      neu.handler = reinterpret_cast<void*>(&acl_wv_fault_catch);
      neu.flags |= SA_SIGINFO;
      raw_rt_sigaction(sig, &neu, nullptr);
    }
    usleep(10000);
  }
  return nullptr;
}
void maybe_install_wv_fault_catch() {
  if (std::getenv("ACL_WV_FAULT_CATCH") == nullptr)
    return;
  static std::atomic<bool> armed{false};
  if (armed.exchange(true))
    return;  // one installer thread, not one per bionic-lib load
  pthread_t t;
  if (pthread_create(&t, nullptr, wv_fault_catch_installer, nullptr) == 0) {
    pthread_detach(t);
    log::i(kTag,
           "ACL_WV_FAULT_CATCH: diagnostic SIGSEGV/BUS catch armed over "
           "crashpad (chromium-lib faults only)");
  }
}

}  // namespace

// ── Java-GL donor bridging (mixed Java-EGL + native-GL apps)
// ───────────────────────────────────── An app that sets up GL via Java
// (EGLImpl.eglMakeCurrent, GLUtils.texImage2D) but RENDERS in native code
// (Telegram's IntroActivity) has a context-currency split: Java GL runs under
// the thread's ART glibc %fs, native GL under the thread's bionic %fs -> a
// DIFFERENT donor (Mesa keys current-context by %fs/TLS), so whichever %fs
// holds the context, the other path renders nothing. Bridge it: run the Java-GL
// Mesa call under the SAME donor native GL uses — key pick_donor by the
// thread's BIONIC %fs (recovered from its glibc %fs via bionic_fs_for) instead
// of the current glibc one. Safe here: this is the -fno-stack-protector TU (no
// canary read through the swapped %fs); the body touches no
// __thread while switched (only stack locals + the Mesa call, whose TLS home IS
// the donor %fs).
extern "C" void acl_gl_run_on_donor(void (*fn)(void*), void* arg) {
  if (fn == nullptr)
    return;
  if (g_gl_pick_donor == nullptr) {
    fn(arg);
    return;
  }
  const std::uintptr_t glibc = tp_read();
  std::uintptr_t bionic = bionic_fs_for(glibc);
  if (bionic == 0) {
    // The app's Java GL setup (loadTexture) runs BEFORE this thread first calls
    // a bionic native (Intro.onDrawFrame), which is what would normally attach
    // it. Attach it NOW so it has a bionic %fs + donor; the later down-call
    // reuses this same bionic TCB (bionic_fs_for), so native GL lands on the
    // SAME donor.
    if (BionicRuntime* rt = BionicRuntime::get()) {
      std::string why;
      rt->attach_current_thread(&why);
      bionic = bionic_fs_for(glibc);
    }
  }
  if (bionic == 0) {
    fn(arg);
    return;
  }  // still not attachable -> can't route
  tp_write(bionic);  // key pick_donor by the bionic %fs
  const std::uintptr_t donor =
      reinterpret_cast<std::uintptr_t (*)()>(g_gl_pick_donor)();
  tp_write(donor);  // Mesa's per-thread TLS home for native GL
  fn(arg);
  tp_write(glibc);  // restore
}
extern "C" void acl_gl_donor_route_set(int on) {
  const std::uintptr_t glibc = tp_read();
  std::lock_guard<std::mutex> lk(g_gl_route_mu);
  for (std::uintptr_t& r : g_gl_route)
    if (r == (on ? 0u : glibc)) {
      r = on ? glibc : 0u;
      return;
    }
}
// Whether the app's native GL goes through the bionic forwarders: their donor
// picker is found once the forwarder libraries load.
extern "C" int acl_gl_native_wired(void) {
  return g_gl_pick_donor != nullptr ? 1 : 0;
}
extern "C" int acl_gl_donor_route_get(void) {
  const std::uintptr_t glibc = tp_read();
  for (std::uintptr_t r : g_gl_route)
    if (r == glibc)
      return 1;
  return 0;
}

// --- glue that flips %fs; must stay in this -fno-stack-protector TU ---

void ndk_set_fs(std::uintptr_t v) {
  set_fs(v);
}
std::uintptr_t ndk_get_fs() {
  return get_fs();
}

// Interpose pthread_getattr_np so ART sees a donor-attached bionic thread's
// REAL stack, not the parked donor's. libart calls
// pthread_getattr_np(pthread_self(), &attr) inside AttachCurrentThreadInternal,
// under the donor %fs a4l swapped to; for a %fs recorded as an attach donor we
// return the borrowing thread's stack (captured at pairing), otherwise delegate
// to glibc's real implementation. The a4l executable's definition interposes
// libart's undefined reference to pthread_getattr_np@GLIBC_2.2.5 (an
// unversioned definition satisfies a versioned reference). Only touches globals
// + the caller's (valid glibc) %fs; lives in this -fno-stack-protector TU.
extern "C" __attribute__((visibility("default"))) int pthread_getattr_np(
    pthread_t thread,
    pthread_attr_t* attr) {
  // attr is never null: glibc declares it nonnull, and dereferences it.
  const std::uintptr_t cur = get_fs();
  if (cur != 0) {
    for (int i = 0; i < kAttachDonorPool; ++i) {
      if (g_borrower_stacks[i].donor_fs.load(std::memory_order_acquire) != cur)
        continue;
      const std::uintptr_t low = g_borrower_stacks[i].low;
      const std::uintptr_t size = g_borrower_stacks[i].size;
      if (low != 0 && size != 0) {
        pthread_attr_init(attr);
        pthread_attr_setstack(attr, reinterpret_cast<void*>(low), size);
        pthread_attr_setguardsize(attr, 0);
        return 0;
      }
      break;
    }
  }
  static int (*real)(pthread_t, pthread_attr_t*) = nullptr;
  if (real == nullptr) {
    // The version glibc first had the symbol at on this architecture.
#if defined(__x86_64__)
    void* p = dlvsym(RTLD_NEXT, "pthread_getattr_np", "GLIBC_2.2.5");
#else
    void* p = dlvsym(RTLD_NEXT, "pthread_getattr_np", "GLIBC_2.17");
#endif
    if (p == nullptr)
      p = dlsym(RTLD_NEXT, "pthread_getattr_np");
    real = reinterpret_cast<int (*)(pthread_t, pthread_attr_t*)>(p);
  }
  return real != nullptr ? real(thread, attr) : -1;
}

bool BionicRuntime_bootstrap(const BionicConfig& cfg,
                             std::uintptr_t* fs,
                             void** dlo,
                             void** dls,
                             void** dle,
                             void** sg) {
  return bootstrap_linker(cfg, fs, dlo, dls, dle, sg);
}

#else  // not x86_64

#if defined(__aarch64__)
// arm64, so far: the linker bootstraps, and a thread that is attached loads
// libraries and calls into them. The JNI boundary, the down-call trampolines,
// the signal shim and the GL forwarders are x86_64 only; each says so where
// it is asked for.
void ndk_set_fs(std::uintptr_t v) {
  tp_set(v);
}
std::uintptr_t ndk_get_fs() {
  return tp_get();
}
bool BionicRuntime_bootstrap(const BionicConfig& cfg,
                             std::uintptr_t* fs,
                             void** dlo,
                             void** dls,
                             void** dle,
                             void** sg) {
  return bootstrap_linker(cfg, fs, dlo, dls, dle, sg);
}
#else
void ndk_set_fs(std::uintptr_t) {}
std::uintptr_t ndk_get_fs() {
  return 0;
}
bool BionicRuntime_bootstrap(const BionicConfig&,
                             std::uintptr_t*,
                             void**,
                             void**,
                             void**,
                             void**) {
  return false;
}
#endif
// No app native GL runs here, so there is no donor thread pointer to route
// to: Java GL calls go straight to the host library on the calling thread.
extern "C" void acl_gl_run_on_donor(void (*fn)(void*), void* arg) {
  if (fn != nullptr)
    fn(arg);
}
extern "C" void acl_gl_donor_route_set(int) {}
extern "C" int acl_gl_donor_route_get(void) {
  return 0;
}
extern "C" int acl_gl_native_wired(void) {
  return 0;
}
// No bionic thread exists to pair, and nothing reads the hooks: the
// trampolines below are only ever reached from a loaded bionic library.
std::uintptr_t ensure_paired_glibc_fs() {
  return 0;
}
NativeGlHooks g_native_gl_hooks;

#endif

// --- portable class surface (compiled in the same TU; no stack-protector) ---

namespace {
BionicRuntime* g_rt = nullptr;
}

BionicRuntime* BionicRuntime::get() noexcept {
  return g_rt;
}

// ── The environment Java sets (set_bionic_env)
// Changes wait in g_env_pending until the runtime is up; g_env_live says it is
// and the pending ones were made. g_env_mu orders every change, as bionic's
// setenv and unsetenv are not safe to call at once.
namespace {
struct EnvChange {
  std::string name;
  std::string value;
  bool unset = false;
  bool overwrite = true;
};
std::mutex g_env_mu;
std::vector<EnvChange> g_env_pending;
bool g_env_live = false;
bool g_env_dropped_told = false;
// More than any loader sets before its first native library; past it a change
// is dropped and said so once.
constexpr std::size_t kMaxPendingEnv = 256;
std::string g_bionic_libc;  // the staged libc.so, set at bootstrap
int (*g_bionic_setenv)(const char*, const char*, int) = nullptr;
int (*g_bionic_unsetenv)(const char*) = nullptr;
bool g_env_fns_tried = false;

// Under g_env_mu, on the thread that made the change.
void apply_env(BionicRuntime& rt, const EnvChange& c) {
  std::string why;
  if (rt.attach_current_thread(&why) == 0) {
    log::w(kTag, "environment: {} not passed to bionic ({})", c.name, why);
    return;
  }
  if (!g_env_fns_tried) {
    g_env_fns_tried = true;
    void* h =
        g_bionic_libc.empty() ? nullptr : rt.load(g_bionic_libc.c_str(), &why);
    if (h != nullptr) {
      g_bionic_setenv =
          reinterpret_cast<int (*)(const char*, const char*, int)>(
              rt.symbol(h, "setenv"));
      g_bionic_unsetenv =
          reinterpret_cast<int (*)(const char*)>(rt.symbol(h, "unsetenv"));
    }
    if (g_bionic_setenv == nullptr || g_bionic_unsetenv == nullptr)
      log::w(kTag,
             "environment: bionic's setenv/unsetenv not found in {}; Java's "
             "changes stay in glibc's environment only",
             g_bionic_libc);
  }
  if (g_bionic_setenv == nullptr || g_bionic_unsetenv == nullptr)
    return;
  BionicRuntime::RunScope scope(rt);
  if (c.unset)
    g_bionic_unsetenv(c.name.c_str());
  else
    g_bionic_setenv(c.name.c_str(), c.value.c_str(), c.overwrite ? 1 : 0);
}

// The runtime is up (instance(), on the bootstrapping thread): make the
// changes that waited, then make each as it comes.
void env_live(BionicRuntime& rt) {
  const std::lock_guard<std::mutex> lock(g_env_mu);
  for (const EnvChange& c : g_env_pending)
    apply_env(rt, c);
  g_env_pending.clear();
  g_env_pending.shrink_to_fit();
  g_env_live = true;
}
}  // namespace

void set_bionic_env(const char* name, const char* value, bool overwrite) {
  if (name == nullptr || *name == '\0')
    return;
  EnvChange c;
  c.name = name;
  c.unset = value == nullptr;
  if (value != nullptr)
    c.value = value;
  c.overwrite = overwrite;
  const std::lock_guard<std::mutex> lock(g_env_mu);
  BionicRuntime* rt = BionicRuntime::get();
  if (g_env_live && rt != nullptr) {
    apply_env(*rt, c);
    return;
  }
  if (g_env_pending.size() >= kMaxPendingEnv) {
    if (!g_env_dropped_told) {
      g_env_dropped_told = true;
      log::w(kTag,
             "environment: over {} changes before the bionic runtime is up; "
             "{} and later ones are not passed to it",
             kMaxPendingEnv, c.name);
    }
    return;
  }
  g_env_pending.push_back(std::move(c));
}

#if (defined(__x86_64__) || defined(__aarch64__)) && \
    ACL_BIONIC_OFFSETS_AVAILABLE
namespace {
// Give a bionic pthread_internal_t the stack the calling thread is really on,
// the glibc thread's, so bionic's unwinder and pthread_getattr_np see it
// rather than a stack bionic never allocated.
void describe_glibc_stack(char* thr) {
  void* stack_base = nullptr;
  std::size_t stack_size = 0;
  pthread_attr_t gattr;
  if (::pthread_getattr_np(::pthread_self(), &gattr) == 0) {
    ::pthread_attr_getstack(&gattr, &stack_base, &stack_size);
    ::pthread_attr_destroy(&gattr);
  }
  if (stack_base == nullptr)
    return;
  *reinterpret_cast<void**>(thr + ACL_BIONIC_OFF_PTHREAD_ATTR +
                            ACL_BIONIC_OFF_ATTR_STACK_BASE) = stack_base;
  *reinterpret_cast<std::size_t*>(thr + ACL_BIONIC_OFF_PTHREAD_ATTR +
                                  ACL_BIONIC_OFF_ATTR_STACK_SIZE) = stack_size;
  *reinterpret_cast<std::uintptr_t*>(thr + ACL_BIONIC_OFF_PTHREAD_STACK_TOP) =
      reinterpret_cast<std::uintptr_t>(stack_base) + stack_size;
}

// The linker's start-up makes the thread it runs on bionic's main thread:
// __libc_init_main_thread_early records its tid as getpid(), and _late points
// the kernel's clear-on-exit tid address at that record. a4l starts bionic on
// whichever thread loads the first native library, which for a Qt app is
// qtMainLoopThread. Taken for the main thread, it was given the process's
// [stack] and RLIMIT_STACK by pthread_getattr_np, a stack it is not on, and
// Qt's JavaScript engine, which sets its limit from that, threw "Maximum call
// stack size exceeded" from bindings that do not recurse. So, on a thread that
// is not the process's first: its own tid and its own stack, and the glibc
// tid address (saved before the bootstrap) back, so glibc still sees the
// thread exit.
void correct_bootstrap_thread(char* thr, int* glibc_tid_address) {
  const auto tid = static_cast<pid_t>(::syscall(SYS_gettid));
  if (glibc_tid_address != nullptr)
    ::syscall(SYS_set_tid_address, glibc_tid_address);
  if (thr == nullptr || tid == ::getpid())
    return;  // the real main thread: bionic's view of it is right
  *reinterpret_cast<pid_t*>(thr + ACL_BIONIC_OFF_PTHREAD_TID) = tid;
  describe_glibc_stack(thr);
  log::i(kTag,
         "bionic bootstrapped on thread {} (not the main thread): gave it its "
         "own tid and stack",
         tid);
}
}  // namespace
#endif

BionicRuntime* BionicRuntime::instance(const BionicConfig& cfg,
                                       std::string* error) {
  if (g_rt)
    return g_rt;
  std::string why;
  if (!cfg.valid(&why)) {
    if (error)
      *error = why;
    return nullptr;
  }
#if !defined(__x86_64__) && !defined(__aarch64__)
  if (error)
    *error = "bionic loader: only x86_64 and arm64 hosts are supported";
  return nullptr;
#endif
  static BionicRuntime rt;
  rt.glibc_fs_ = ndk_get_fs();  // this (main) thread's glibc thread pointer,
                                // before bootstrap
  std::uintptr_t fs = 0;
  void *dlo = nullptr, *dls = nullptr, *dle = nullptr, *sg = nullptr;
  // The bootstrap repoints this thread's clear-on-exit tid address (see
  // correct_bootstrap_thread); keep glibc's to put back. Null if the kernel
  // will not say (PR_GET_TID_ADDRESS needs CONFIG_CHECKPOINT_RESTORE).
  int* glibc_tid_address = nullptr;
  if (::prctl(PR_GET_TID_ADDRESS, &glibc_tid_address, 0, 0, 0) != 0)
    glibc_tid_address = nullptr;
  if (!BionicRuntime_bootstrap(cfg, &fs, &dlo, &dls, &dle, &sg)) {
    if (error)
      *error = "bionic loader: linker bootstrap failed (see log)";
    return nullptr;
  }
  rt.bionic_fs_ = fs;
  rt.dlopen_fn_ = dlo;
  rt.dlsym_fn_ = dls;
  rt.dlerror_fn_ = dle;
  rt.shared_globals_fn_ = sg;
  g_rt = &rt;
#if defined(__x86_64__) || defined(__aarch64__)
  // The bootstrapping thread is attached by construction: __linker_init built
  // it a real bionic TCB and migrated it to a permanent mapping. Record that as
  // this thread's.
  t_bionic_fs = fs;
  register_fs_pair(
      fs,
      rt.glibc_fs_);  // so this thread's up-calls find their way back to glibc
#if ACL_BIONIC_OFFSETS_AVAILABLE
  correct_bootstrap_thread(static_cast<char*>(rt.bootstrap_thread_struct()),
                           glibc_tid_address);
#else
  if (glibc_tid_address != nullptr)
    ::syscall(SYS_set_tid_address, glibc_tid_address);
#endif
#endif
  // bionic's thread list calls (see g_bionic_thread_add): libc's load base from
  // an exported function's address, and the two local symbols from its table.
  void* libc_handle = nullptr;
  {
    const std::string libc = cfg.sysroot + "/libc.so";
    {
      const std::lock_guard<std::mutex> lock(g_env_mu);
      g_bionic_libc = libc;
    }
    std::string err;
    void* h = rt.load(libc.c_str(), &err);
    libc_handle = h;
    const auto kill_at = reinterpret_cast<std::uintptr_t>(
        h ? rt.symbol(h, "pthread_kill") : nullptr);
    const std::uintptr_t kill_off = find_sym(libc.c_str(), 0, "pthread_kill");
    const std::uintptr_t add_off = find_sym(
        libc.c_str(), 0, "_Z22__pthread_internal_addP18pthread_internal_t");
    const std::uintptr_t remove_off = find_sym(
        libc.c_str(), 0, "_Z25__pthread_internal_removeP18pthread_internal_t");
    if (kill_at != 0 && kill_off != 0 && add_off != 0 && remove_off != 0) {
      const std::uintptr_t base = kill_at - kill_off;
      g_bionic_thread_add = reinterpret_cast<void (*)(void*)>(base + add_off);
      g_bionic_thread_remove =
          reinterpret_cast<void (*)(void*)>(base + remove_off);
    } else {
      log::w(kTag,
             "bionic's thread list not found in {} (a stripped libc?): an "
             "attached thread's pthread_t is unknown to pthread_kill",
             libc);
    }
  }
#if defined(__aarch64__) && ACL_BIONIC_OFFSETS_AVAILABLE
  acl_ndk_tls_disp = static_cast<std::int64_t>(
                         reinterpret_cast<std::uintptr_t>(&t_bionic_fs)) -
                     static_cast<std::int64_t>(rt.glibc_fs_);
#endif
  take_guest_sigaction(rt, libc_handle);
  // Measure the slot's fixed displacement from the thread pointer: done here,
  // on this thread, under its glibc %fs (ndk_get_fs() is its glibc base, ==
  // rt.glibc_fs_). On both architectures: bionic_fs_at reaches a donor's slot
  // through it when a thread detaches. It was set on x86-64 alone, so on
  // arm64 a detach cleared the word at the donor's thread pointer (its DTV
  // pointer) and left the slot as it was. The next thread to borrow that donor
  // ran its natives on the detached thread's TCB, and its first call back up
  // found no pairing and aborted (Trailforks' Mapbox workers, most runs).
  g_tls_disp = static_cast<std::int64_t>(
                   reinterpret_cast<std::uintptr_t>(&t_bionic_fs)) -
               static_cast<std::int64_t>(rt.glibc_fs_);
#if defined(__x86_64__)
  // The x86-64 trampolines encode it as a disp32.
  if (g_tls_disp < INT32_MIN || g_tls_disp > INT32_MAX) {
    if (error)
      *error = "bionic loader: TLS slot displacement does not fit a disp32";
    g_rt = nullptr;
    return nullptr;  // the trampoline encodes it as a disp32; refuse rather
                     // than emit a wrong one
  }
#endif
  log::i(kTag, "bionic linker bootstrapped in-process (fs={:#x})", fs);
  env_live(rt);
  return g_rt;
}

void* BionicRuntime::bootstrap_thread_struct() const noexcept {
#if (defined(__x86_64__) || defined(__aarch64__)) && \
    ACL_BIONIC_OFFSETS_AVAILABLE
  if (bionic_fs_ == 0)
    return nullptr;
  return reinterpret_cast<void**>(bionic_fs_)[ACL_BIONIC_TLS_SLOT_THREAD_ID_];
#else
  return nullptr;
#endif
}

std::uintptr_t BionicRuntime::current_thread_fs() noexcept {
#if defined(__x86_64__) || defined(__aarch64__)
  return t_bionic_fs;
#else
  return 0;
#endif
}

// Run bionic code as THIS thread — never as the bootstrapping thread. Using
// rt.bionic_fs_ here would hand a second thread the main thread's TCB, which is
// the whole hazard attach exists to remove (shared errno / pthread_self / TLS
// keys / DTV). Attaching is explicit (attach_current_thread), so an unattached
// thread here is a bug in a4l, not something to paper over by borrowing another
// thread's TCB.
BionicRuntime::RunScope::RunScope(BionicRuntime&) : saved_(ndk_get_fs()) {
  const std::uintptr_t fs = BionicRuntime::current_thread_fs();
  if (fs == 0)
    acl_ndk_unattached();  // [[noreturn]]
  ndk_set_fs(fs);
}
BionicRuntime::RunScope::~RunScope() {
  ndk_set_fs(saved_);
}

// ── attach-as-bionic
// ─────────────────────────────────────────────────────────────────────────
// Build this thread a bionic TCB the way bionic's own __allocate_thread does,
// using the layout measured from the staged bionic (bionic_offsets.h — never
// hand-copied structs; see tools/gen-bionic-offsets.sh). Deliberately NOT a
// copy of the bootstrapping thread's block: that block holds bionic_tls
// (pthread key_data, locale, the cleanup stack), which must not be inherited,
// and its module TLS holds that thread's current values where a new thread
// needs the pristine init images. So: zero, then re-init.
std::uintptr_t BionicRuntime::attach_current_thread(std::string* error) {
#if !defined(__x86_64__) && !defined(__aarch64__)
  if (error)
    *error = "attach: only x86_64 and arm64 are supported";
  return 0;
#elif !ACL_BIONIC_OFFSETS_AVAILABLE
  if (error)
    *error =
        "attach: built without bionic offsets (no AOSP at build time; see "
        "tools/gen-bionic-offsets.sh)";
  return 0;
#else
  if (t_bionic_fs != 0)
    return t_bionic_fs;  // idempotent
  // A bionic-born thread (e.g. a Chromium engine thread created by bionic
  // pthread_create) that first entered ART through w_AttachCurrentThread / an
  // ensure_paired_glibc_fs up-call is ALREADY paired: its ORIGINAL bionic TCB
  // was registered against the glibc donor %fs it is now running Java on. A JNI
  // down-call out of that Java must land on that original TCB — where the
  // thread's native C++ thread_locals live (e.g. Chromium's SequencedTaskRunner
  // CurrentDefaultHandle) — not a freshly minted one. Minting a second TCB
  // hides that thread-local state (native CHECKs then fire) and leaves two
  // bionic TCBs paired to one glibc %fs, desynchronizing the up/down-call swaps
  // (a source of stray %fs=0 faults). Recover and reuse the original via the
  // reverse pairing lookup.
  if (const std::uintptr_t paired = bionic_fs_for(ndk_get_fs())) {
    t_bionic_fs =
        paired;  // cache on this (glibc/donor) %fs for the down-call fast path
    return paired;
  }
  auto fail = [&](const char* why) -> std::uintptr_t {
    if (error)
      *error = why;
    return 0;
  };
  if (shared_globals_fn_ == nullptr)
    return fail("attach: linker exposed no __loader_shared_globals");

  // 1. The linker owns the authoritative layout of a static TLS block; libc
  // reads it through the
  //    same pointer. Reading it needs no bionic %fs — it is plain memory.
  const auto* sg = static_cast<const char*>(
      reinterpret_cast<void* (*)()>(shared_globals_fn_)());
  if (sg == nullptr)
    return fail("attach: __loader_shared_globals returned null");
  auto sz_at = [](const char* p, std::size_t off) {
    return *reinterpret_cast<const std::size_t*>(p + off);
  };
  const char* layout = sg + ACL_BIONIC_OFF_SG_STATIC_TLS_LAYOUT;
  const std::size_t tls_size = sz_at(layout, ACL_BIONIC_OFF_LAYOUT_SIZE);
  const std::size_t tls_align = sz_at(layout, ACL_BIONIC_OFF_LAYOUT_ALIGNMENT);
  const std::size_t off_tcb = sz_at(layout, ACL_BIONIC_OFF_LAYOUT_BIONIC_TCB);
  const std::size_t off_tls = sz_at(layout, ACL_BIONIC_OFF_LAYOUT_BIONIC_TLS);
  // If the offsets we were built with do not describe the bionic we loaded,
  // these are garbage. Refuse: a bad TCB corrupts memory somewhere else rather
  // than failing here.
  if (tls_size == 0 || tls_size > (1u << 24) || off_tcb >= tls_size ||
      off_tls >= tls_size || tls_align == 0 || tls_align > boot_page())
    return fail(
        "attach: implausible static TLS layout — the staged bionic does not "
        "match the "
        "offsets acl was built with (rebuild with the same $AOSP)");

  // 2. A fresh, zeroed block (mmap is zero-filled), page-aligned, which covers
  // any bionic
  //    alignment up to a page.
  void* block = ::mmap(nullptr, boot_page_up(tls_size), PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (block == MAP_FAILED)
    return fail("attach: mmap of the static TLS block failed");
  auto* blk = static_cast<char*>(block);

  // 3. Seed each static module's TLS from its init image (bionic's
  // __init_static_tls). The module
  //    table is read without bionic's rwlock: taking it would mean calling
  //    bionic code, and this thread has no TCB yet — that is the
  //    chicken-and-egg attach exists to break. Safe in practice because the
  //    static modules are fixed after startup; a dlopen racing an attach could
  //    still move the table, which is a known narrow race (docs/ndk-scope.md).
  const char* mods = sg + ACL_BIONIC_OFF_SG_TLS_MODULES;
  const std::size_t module_count =
      sz_at(mods, ACL_BIONIC_OFF_TLSMODULES_MODULE_COUNT);
  const char* table = *reinterpret_cast<const char* const*>(
      mods + ACL_BIONIC_OFF_TLSMODULES_MODULE_TABLE);
  for (std::size_t i = 0; table != nullptr && i < module_count; ++i) {
    const char* m = table + i * ACL_BIONIC_SIZEOF_TLSMODULE;
    const std::size_t static_offset =
        sz_at(m, ACL_BIONIC_OFF_TLSMODULE_STATIC_OFFSET);
    if (static_offset == SIZE_MAX)
      break;  // all static modules precede the dynamic ones
    const std::size_t init_size =
        sz_at(m, ACL_BIONIC_OFF_TLSMODULE_SEG_INIT_SIZE);
    const void* init_ptr = *reinterpret_cast<const void* const*>(
        m + ACL_BIONIC_OFF_TLSMODULE_SEG_INIT_PTR);
    if (init_size == 0 || init_ptr == nullptr)
      continue;  // .tbss: stays zero
    if (static_offset + init_size > tls_size) {
      ::munmap(block, boot_page_up(tls_size));
      return fail(
          "attach: a TLS module's init image does not fit the block (layout "
          "mismatch)");
    }
    std::memcpy(blk + static_offset, init_ptr, init_size);
  }

  // 4. The thread struct. Bionic carves this out of the stack it allocates; a4l
  // did not allocate
  //    this thread's stack, so give it its own mapping (zeroed, and never freed
  //    — see the thread-exit gap in docs/ndk-scope.md).
  void* thread =
      ::mmap(nullptr, boot_page_up(ACL_BIONIC_SIZEOF_PTHREAD_INTERNAL),
             PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (thread == MAP_FAILED) {
    ::munmap(block, boot_page_up(tls_size));
    return fail("attach: mmap of pthread_internal_t failed");
  }
  auto* thr = static_cast<char*>(thread);
  *reinterpret_cast<pid_t*>(thr + ACL_BIONIC_OFF_PTHREAD_TID) =
      static_cast<pid_t>(::syscall(SYS_gettid));
  *reinterpret_cast<void**>(thr + ACL_BIONIC_OFF_PTHREAD_BIONIC_TLS) =
      blk + off_tls;
  // Describe the stack this code is REALLY on.
  describe_glibc_stack(thr);

  // 5. The TCB slots, indexed from the thread pointer. The first slot's index,
  //    MIN_TLS_SLOT, is 0 on x86_64, where the thread pointer is the TCB, and
  //    negative on arm64, where the TCB starts below it.
  auto** tcb =
      reinterpret_cast<void**>(blk + off_tcb) - ACL_BIONIC_MIN_TLS_SLOT_;
#if defined(__x86_64__)
  tcb[ACL_BIONIC_TLS_SLOT_SELF_] =
      static_cast<void*>(tcb);  // x86_64 reads TLS vars through %fs:0
#endif
  tcb[ACL_BIONIC_TLS_SLOT_THREAD_ID_] = thread;
  tcb[ACL_BIONIC_TLS_SLOT_BIONIC_TLS_] = blk + off_tls;
  // The stack canary is process-wide; take it from the bootstrapping thread's
  // TCB rather than dlsym'ing __stack_chk_guard. A wrong value here would fail
  // every bionic function's epilogue.
  tcb[ACL_BIONIC_TLS_SLOT_STACK_GUARD_] =
      reinterpret_cast<void**>(bionic_fs_)[ACL_BIONIC_TLS_SLOT_STACK_GUARD_];
  // An all-zero DTV: generation 0 is kTlsGenerationNone, so the first
  // dynamic-TLS access lazily builds this thread's real DTV, and
  // __free_dynamic_tls's chain-walk stops here instead of handing our memory to
  // bionic's allocator. One process-wide instance is what bionic itself does
  // (static const TlsDtv zero_dtv). The slot points at the *generation field*,
  // not the base.
  tcb[ACL_BIONIC_TLS_SLOT_DTV_] = g_zero_dtv + ACL_BIONIC_OFF_TLSDTV_GENERATION;

  t_bionic_fs = reinterpret_cast<std::uintptr_t>(tcb);
  // The up-call thunks run under bionic %fs, where this thread's glibc TLS is
  // unreachable, so the pairing has to be looked up by bionic %fs — register it
  // before any native can up-call.
  register_fs_pair(t_bionic_fs, ndk_get_fs());
  // On bionic's thread list, as a thread of bionic's own is (see
  // g_bionic_thread_add).
  if (g_bionic_thread_add != nullptr)
    on_bionic_fs(t_bionic_fs, g_bionic_thread_add, thread);

  // Hand everything this thread owns to a glibc key destructor, which runs on
  // this thread when it exits (see release_attached_thread). Failing to arm
  // that is a leak, not a correctness problem, so it is reported rather than
  // fatal.
  std::call_once(g_attached_key_once, [] {
    if (::pthread_key_create(&g_attached_key, &release_attached_thread) != 0)
      log::w(kTag,
             "pthread_key_create failed; attached threads will leak their TCB "
             "at exit");
  });
  auto* owned = new AttachedThread{
      block, boot_page_up(tls_size), thread,
      boot_page_up(ACL_BIONIC_SIZEOF_PTHREAD_INTERNAL), t_bionic_fs};
  if (::pthread_setspecific(g_attached_key, owned) != 0) {
    log::w(kTag,
           "pthread_setspecific failed; this thread will leak its bionic TCB "
           "at exit");
    delete owned;
  }
  log::i(kTag, "attached thread {} to bionic (tcb={:#x})",
         ::syscall(SYS_gettid), t_bionic_fs);
  return t_bionic_fs;
#endif
}

void* BionicRuntime::load(const char* abs_path,
                          std::string* error,
                          bool global) {
  if (!abs_path || abs_path[0] != '/') {
    if (error)
      *error = "bionic load: absolute path required";
    return nullptr;
  }
  void* h = nullptr;
  const char* why = nullptr;
  {
    RunScope scope(*this);
    // 2 = RTLD_NOW; 0x100 = RTLD_GLOBAL (bionic). A later RTLD_GLOBAL dlopen of
    // an already-loaded library promotes it into the global group.
    const int flags = global ? (2 | 0x100) : 2;
    h = reinterpret_cast<void* (*)(const char*, int, const void*)>(dlopen_fn_)(
        abs_path, flags, dlopen_fn_);
    // Take only the POINTER here. Building the std::string inside this scope
    // would call glibc's malloc under bionic %fs, and malloc reads its tcache
    // out of glibc TLS — so the failure path would segfault inside the
    // allocator instead of reporting why the load failed. (dlerror's buffer is
    // bionic's, but reading it from glibc %fs is just a memory read.)
    if (h == nullptr && dlerror_fn_ != nullptr)
      why = reinterpret_cast<const char* (*)()>(dlerror_fn_)();
  }
  if (h == nullptr && error != nullptr)
    *error = why != nullptr ? why : "dlopen failed";
  return h;
}

void* BionicRuntime::symbol(void* handle, const char* name) {
  if (!handle || !name)
    return nullptr;
  RunScope scope(*this);
  return reinterpret_cast<void* (*)(void*, const char*, const void*)>(
      dlsym_fn_)(handle, name, dlsym_fn_);
}

// --- bidirectional-boundary self-test (the JNI up-call mechanism, in
// miniature) ---
#if defined(__x86_64__) || defined(__aarch64__)
namespace {
int (*g_glibc_cb)(int) = nullptr;
std::uintptr_t g_up_glibc_fs = 0, g_up_bionic_fs = 0;
// Entered under bionic %fs (called from the bionic .so). Restore glibc for the
// callback, then bionic. Lives in this -fno-stack-protector TU. Models a JNIEnv
// function-pointer trampoline.
int upcall_trampoline(int x) {
  ndk_set_fs(g_up_glibc_fs);
  int r = g_glibc_cb(x);
  ndk_set_fs(g_up_bionic_fs);
  return r;
}
}  // namespace
#endif

int BionicRuntime::run_boundary_selftest(void* bionic_fn,
                                         int (*cb)(int),
                                         int x) {
#if defined(__x86_64__) || defined(__aarch64__)
  if (!bionic_fn || !cb)
    return -1;
  g_glibc_cb = cb;
  g_up_glibc_fs = glibc_fs_;
  g_up_bionic_fs = bionic_fs_;
  RunScope scope(*this);  // %fs -> bionic for the down-call
  return reinterpret_cast<int (*)(int (*)(int), int)>(bionic_fn)(
      &upcall_trampoline, x);
#else
  (void)bionic_fn;
  (void)cb;
  (void)x;
  return -1;
#endif
}

// --- JNIEnv/JavaVM boundary trampolines (Rung 4b): each thunk runs the real
// (glibc/ART) function under glibc %fs, so a bionic .so's JNI_OnLoad can call
// GetEnv/FindClass/RegisterNatives across the boundary. Only the
// JNI_OnLoad/RegisterNatives slots are thunked so far. ---
#if ACL_HAVE_JNI
#if defined(__x86_64__) || defined(__aarch64__)
namespace {
// Wrapper handles: first member is the fn table (JNIEnv/JavaVM ABI), then the
// real object.
struct WrapEnv {
  const JniEnvTable* functions;
  JNIEnv* real;
};
struct WrapVM {
  const JniVmTable* functions;
  JavaVM* real;
};
JniEnvTable g_env_tbl;
JniVmTable g_vm_tbl;
WrapVM g_wrap_vm;

// The wrapped JNIEnv is PER-THREAD: a JNIEnv belongs to one thread, so wrapping
// ART's env in a single global would hand every thread the env of whichever
// thread loaded the library. The down-call trampoline fills this in for the
// calling thread (functions + the real env ART just passed it) before swapping
// %fs, so every up-call out of a native lands on that thread's env.
// initial-exec for the same reason as t_bionic_fs: the trampoline addresses it
// off the thread pointer with a fixed displacement.
__thread __attribute__((tls_model("initial-exec"))) WrapEnv t_wrap_env;
std::int64_t g_wrap_disp =
    0;  // &t_wrap_env - glibc %fs base; constant across threads

// A thread's t_wrap_env and t_bionic_fs, addressed from its glibc thread
// pointer as a value. A function that swaps the thread pointer must reach them
// this way and not by name. The compiler takes the thread pointer for constant
// across a function, so it may compute `&t_wrap_env` on either side of a swap:
// at -O2 GCC computes it in w_GetEnv after the bionic thread pointer is back,
// and the env handed to the app library is an address under bionic's TCB.
// Both displacements are recorded before any app library runs.
inline WrapEnv* wrap_env_at(std::uintptr_t glibc_fs) {
  return reinterpret_cast<WrapEnv*>(glibc_fs +
                                    static_cast<std::uintptr_t>(g_wrap_disp));
}
inline std::uintptr_t* bionic_fs_at(std::uintptr_t glibc_fs) {
  return reinterpret_cast<std::uintptr_t*>(
      glibc_fs + static_cast<std::uintptr_t>(g_tls_disp));
}

// Entered under the CALLING thread's bionic %fs (from its native code); restore
// that same thread's glibc %fs for the real call, then put its bionic one back.
// Never a constant pair: restoring the bootstrapping thread's glibc %fs here
// would detach whatever thread is actually up-calling from its own TLS — the
// same corruption the down-call trampoline avoids (ART's Thread::Current() is a
// TLS read). Saving what we entered with also composes with re-entrancy exactly
// as before.
struct ToGlibc {
  std::uintptr_t bionic_fs;
  std::uintptr_t glibc_fs;
  ToGlibc() : bionic_fs(ndk_get_fs()), glibc_fs(glibc_fs_for(bionic_fs)) {
    if (glibc_fs == 0)
      acl_ndk_unattached();  // [[noreturn]]: no pairing => whose TLS is this?
    ndk_set_fs(glibc_fs);
  }
  ~ToGlibc() { ndk_set_fs(bionic_fs); }
};

// The real ART env behind a wrapped env, RECOVERING it if the wrap env's `real`
// slot is null. That slot is normally filled by the down-call trampoline /
// wrap_java_vm / GetEnv / Attach for the calling thread, but a native lib can
// reach a wrapper with an unfilled env (observed: YouTube's libelements
// JNI_OnLoad calling DeleteLocalRef with real==null), and dereferencing null
// crashes every wrapper. Recover by asking the REAL VM for THIS thread's env
// (under glibc %fs) and cache it back. Cheap on the hot path (a null check);
// the GetEnv only runs on the miss.
inline JNIEnv* wrap_real(JNIEnv* e) {
  WrapEnv* w = reinterpret_cast<WrapEnv*>(e);
  if (w->real != nullptr)
    return w->real;
  ToGlibc g;  // GetEnv on the real VM must run under glibc %fs
  if (g_wrap_vm.real != nullptr) {
    JNIEnv* tmp = nullptr;
    if (g_wrap_vm.real->functions->GetEnv(g_wrap_vm.real,
                                          reinterpret_cast<void**>(&tmp),
                                          JNI_VERSION_1_6) == JNI_OK &&
        tmp != nullptr)
      w->real = tmp;
  }
  return w->real;
}

#define R() JNIEnv* r = wrap_real(e)
#define RF r->functions

// Fixed-signature thunks: run the real slot under glibc %fs, forwarding args
// unchanged.
#define T0(RET, N)               \
  RET JNICALL w_##N(JNIEnv* e) { \
    R();                         \
    ToGlibc g;                   \
    return RF->N(r);             \
  }
#define T0V(N)                    \
  void JNICALL w_##N(JNIEnv* e) { \
    R();                          \
    ToGlibc g;                    \
    RF->N(r);                     \
  }
#define T1(RET, N, A1)                  \
  RET JNICALL w_##N(JNIEnv* e, A1 a1) { \
    R();                                \
    ToGlibc g;                          \
    return RF->N(r, a1);                \
  }
#define T1V(N, A1)                       \
  void JNICALL w_##N(JNIEnv* e, A1 a1) { \
    R();                                 \
    ToGlibc g;                           \
    RF->N(r, a1);                        \
  }
#define T2(RET, N, A1, A2)                     \
  RET JNICALL w_##N(JNIEnv* e, A1 a1, A2 a2) { \
    R();                                       \
    ToGlibc g;                                 \
    return RF->N(r, a1, a2);                   \
  }
#define T2V(N, A1, A2)                          \
  void JNICALL w_##N(JNIEnv* e, A1 a1, A2 a2) { \
    R();                                        \
    ToGlibc g;                                  \
    RF->N(r, a1, a2);                           \
  }
#define T3(RET, N, A1, A2, A3)                        \
  RET JNICALL w_##N(JNIEnv* e, A1 a1, A2 a2, A3 a3) { \
    R();                                              \
    ToGlibc g;                                        \
    return RF->N(r, a1, a2, a3);                      \
  }
#define T3V(N, A1, A2, A3)                             \
  void JNICALL w_##N(JNIEnv* e, A1 a1, A2 a2, A3 a3) { \
    R();                                               \
    ToGlibc g;                                         \
    RF->N(r, a1, a2, a3);                              \
  }
#define T4(RET, N, A1, A2, A3, A4)                           \
  RET JNICALL w_##N(JNIEnv* e, A1 a1, A2 a2, A3 a3, A4 a4) { \
    R();                                                     \
    ToGlibc g;                                               \
    return RF->N(r, a1, a2, a3, a4);                         \
  }
#define T4V(N, A1, A2, A3, A4)                                \
  void JNICALL w_##N(JNIEnv* e, A1 a1, A2 a2, A3 a3, A4 a4) { \
    R();                                                      \
    ToGlibc g;                                                \
    RF->N(r, a1, a2, a3, a4);                                 \
  }

T0(jint, GetVersion)
T4(jclass, DefineClass, const char*, jobject, const jbyte*, jsize)
// The class loader of the app that last loaded a bionic lib (set by the
// nativeLoad hook). A JNI FindClass from that lib's JNI_OnLoad / native threads
// searches the system class loader, so app classes
// (io/flutter/embedding/engine/FlutterJNI, ...) miss — on real Android ART sets
// a class-loader override around JNI_OnLoad from Runtime.nativeLoad's
// ClassLoader arg. We do the equivalent as a FindClass fallback via this
// loader. A global ref; one live at a time is enough.
jobject g_app_class_loader = nullptr;

// The class loader of the library this thread is loading, null outside a load.
// Read and written under glibc's %fs. Its JNI_OnLoad finds that loader's
// classes, as on Android. ART's FindClass looks in the app's on the main
// thread, and Gmail and the WebView each have an org.jni_zero.JniZero: Chromium
// took Gmail's, and its loader for all that followed.
thread_local jobject t_loading_class_loader = nullptr;

// loader.loadClass(a/B), or null with no exception pending.
jclass load_class(JNIEnv* r, jobject loader, const char* name) {
  std::string dotted(name);
  for (char& ch : dotted)
    if (ch == '/')
      ch = '.';  // JNI 'a/B' -> dotted 'a.B' for loadClass
  jclass c = nullptr;
  jstring jn = RF->NewStringUTF(r, dotted.c_str());
  jclass loaderCls = RF->GetObjectClass(r, loader);
  jmethodID lc = loaderCls != nullptr
                     ? RF->GetMethodID(r, loaderCls, "loadClass",
                                       "(Ljava/lang/String;)Ljava/lang/Class;")
                     : nullptr;
  if (lc != nullptr)
    c = static_cast<jclass>(RF->CallObjectMethod(r, loader, lc, jn));
  if (RF->ExceptionCheck(r)) {
    RF->ExceptionClear(r);
    c = nullptr;
  }
  if (jn != nullptr)
    RF->DeleteLocalRef(r, jn);
  if (loaderCls != nullptr)
    RF->DeleteLocalRef(r, loaderCls);
  return c;
}

jclass JNICALL w_FindClass(JNIEnv* e, const char* a1) {
  R();
  ToGlibc g;
  jclass c = nullptr;
  bool via_loader = false;
  if (t_loading_class_loader != nullptr && a1 != nullptr && a1[0] != '[') {
    c = load_class(r, t_loading_class_loader, a1);
    via_loader = c != nullptr;
  }
  if (c == nullptr)
    c = RF->FindClass(r, a1);
  if (c == nullptr && g_app_class_loader != nullptr && a1 != nullptr) {
    RF->ExceptionClear(r);  // FindClass left a pending
                            // ClassNotFound/NoClassDefFound; retry cleanly
    c = load_class(r, g_app_class_loader, a1);
    via_loader = c != nullptr;
  }
  static const bool diag = std::getenv("ACL_NDK_JNI_DIAG") != nullptr;
  if (diag)
    log::i(kTag, "jni FindClass({}) -> {}{}", a1 ? a1 : "?", c ? "ok" : "NULL",
           via_loader ? " (via app loader)" : "");
  return c;
}
T1(jmethodID, FromReflectedMethod, jobject)
T1(jfieldID, FromReflectedField, jobject)
T3(jobject, ToReflectedMethod, jclass, jmethodID, jboolean)
T1(jclass, GetSuperclass, jclass)
T2(jboolean, IsAssignableFrom, jclass, jclass)
T3(jobject, ToReflectedField, jclass, jfieldID, jboolean)
T1(jint, Throw, jthrowable)
T2(jint, ThrowNew, jclass, const char*)
T0(jthrowable, ExceptionOccurred)
T0V(ExceptionDescribe)
T0V(ExceptionClear)
T1V(FatalError, const char*)
T1(jint, PushLocalFrame, jint)
T1(jobject, PopLocalFrame, jobject)
T1(jobject, NewGlobalRef, jobject)
T1V(DeleteGlobalRef, jobject)
T1V(DeleteLocalRef, jobject)
T2(jboolean, IsSameObject, jobject, jobject)
T1(jobject, NewLocalRef, jobject)
T1(jint, EnsureLocalCapacity, jint)
T1(jobject, AllocObject, jclass)
T1(jclass, GetObjectClass, jobject)
T2(jboolean, IsInstanceOf, jobject, jclass)
T3(jmethodID, GetMethodID, jclass, const char*, const char*)
T3(jfieldID, GetFieldID, jclass, const char*, const char*)
T3(jmethodID, GetStaticMethodID, jclass, const char*, const char*)
T3(jfieldID, GetStaticFieldID, jclass, const char*, const char*)
T2(jstring, NewString, const jchar*, jsize)
T1(jsize, GetStringLength, jstring)
T2(const jchar*, GetStringChars, jstring, jboolean*)
T2V(ReleaseStringChars, jstring, const jchar*)
T1(jstring, NewStringUTF, const char*)
T1(jsize, GetStringUTFLength, jstring)
T2(const char*, GetStringUTFChars, jstring, jboolean*)
T2V(ReleaseStringUTFChars, jstring, const char*)
T1(jsize, GetArrayLength, jarray)
T3(jobjectArray, NewObjectArray, jsize, jclass, jobject)
T2(jobject, GetObjectArrayElement, jobjectArray, jsize)
T3V(SetObjectArrayElement, jobjectArray, jsize, jobject)
T1(jint, UnregisterNatives, jclass)
T1(jint, MonitorEnter, jobject)
T1(jint, MonitorExit, jobject)
T4V(GetStringRegion, jstring, jsize, jsize, jchar*)
T4V(GetStringUTFRegion, jstring, jsize, jsize, char*)
T2(void*, GetPrimitiveArrayCritical, jarray, jboolean*)
T3V(ReleasePrimitiveArrayCritical, jarray, void*, jint)
T2(const jchar*, GetStringCritical, jstring, jboolean*)
T2V(ReleaseStringCritical, jstring, const jchar*)
T1(jweak, NewWeakGlobalRef, jobject)
T1V(DeleteWeakGlobalRef, jweak)
T0(jboolean, ExceptionCheck)
T2(jobject, NewDirectByteBuffer, void*, jlong)
T1(void*, GetDirectBufferAddress, jobject)
T1(jlong, GetDirectBufferCapacity, jobject)
T1(jobjectRefType, GetObjectRefType, jobject)

// Attach this thread on first use, from the down-call trampoline. Runs on the
// caller's own glibc %fs (nothing swapped yet), so the host allocator and log
// are safe here. Returns the thread's bionic thread pointer; never returns 0 —
// a native that cannot be given a TCB must not run.
extern "C" std::uintptr_t acl_ndk_attach_now() {
  BionicRuntime* rt = BionicRuntime::get();
  std::string why;
  const std::uintptr_t fs = rt != nullptr ? rt->attach_current_thread(&why) : 0;
  if (fs == 0) {
    log::e(kTag, "cannot attach this thread to bionic: {}",
           why.empty() ? "no runtime" : why);
    acl_ndk_unattached();  // [[noreturn]]
  }
  return fs;
}

#if defined(__x86_64__)
// The trampoline's slow path, called once per thread. It must preserve every
// argument register across the attach call, because the trampoline is
// signature-agnostic — it cannot know which of rdi/rsi/rdx/rcx/r8/r9 or xmm0-7
// carry this native's arguments, so it saves all of them. Written as real
// assembly rather than emitted bytes: the assembler checks it, and it is
// identical for every native, so make_downcall only has to call it. Returns the
// bionic %fs in %rax (the ABI's return register, and not an argument register).
//
// Alignment: entered with %rsp ≡ 8 (mod 16) after the trampoline's call, so
// subtracting 0xC8 (≡ 8) lands %rsp 16-byte aligned — which both movaps and the
// ABI's "%rsp ≡ 0 at a call" require.
asm(R"(
    .text
    .globl acl_ndk_attach_thunk
    .hidden acl_ndk_attach_thunk
    .type acl_ndk_attach_thunk,@function
acl_ndk_attach_thunk:
    // The trampoline calls this through a register: the landing pad for
    // indirect branch tracking (CET IBT) where a4l is built with
    // -fcf-protection and it is on. A no-op otherwise.
    endbr64
    subq  $0xC8, %rsp
    movaps %xmm0, 0x00(%rsp)
    movaps %xmm1, 0x10(%rsp)
    movaps %xmm2, 0x20(%rsp)
    movaps %xmm3, 0x30(%rsp)
    movaps %xmm4, 0x40(%rsp)
    movaps %xmm5, 0x50(%rsp)
    movaps %xmm6, 0x60(%rsp)
    movaps %xmm7, 0x70(%rsp)
    movq  %rdi, 0x80(%rsp)
    movq  %rsi, 0x88(%rsp)
    movq  %rdx, 0x90(%rsp)
    movq  %rcx, 0x98(%rsp)
    movq  %r8,  0xA0(%rsp)
    movq  %r9,  0xA8(%rsp)
    call  acl_ndk_attach_now
    movq  0x80(%rsp), %rdi
    movq  0x88(%rsp), %rsi
    movq  0x90(%rsp), %rdx
    movq  0x98(%rsp), %rcx
    movq  0xA0(%rsp), %r8
    movq  0xA8(%rsp), %r9
    movaps 0x00(%rsp), %xmm0
    movaps 0x10(%rsp), %xmm1
    movaps 0x20(%rsp), %xmm2
    movaps 0x30(%rsp), %xmm3
    movaps 0x40(%rsp), %xmm4
    movaps 0x50(%rsp), %xmm5
    movaps 0x60(%rsp), %xmm6
    movaps 0x70(%rsp), %xmm7
    addq  $0xC8, %rsp
    ret
    .size acl_ndk_attach_thunk,.-acl_ndk_attach_thunk
)");
extern "C" std::uintptr_t acl_ndk_attach_thunk();

#endif  // __x86_64__

// ── JNI down-call profiler (ACL_NDK_CALLPROF)
// ────────────────────────────────────────────────── A gated per-call counter
// emitted into the down-call trampoline (lock incq), plus a logger thread that
// prints the count each 250ms. Correlate the rate with an app-log window (e.g.
// libGDX's findDisjunctAreas) to see whether a stall is JNI-down-call-bound
// (millions of native calls) vs pure Java/native compute. Off by default: the
// incq is only emitted when the env var is set.
std::atomic<std::uint64_t> g_ndk_downcall_count{0};
bool ndk_callprof() {
  static const bool on = std::getenv("ACL_NDK_CALLPROF") != nullptr;
  return on;
}
void* callprof_logger(void*) {
  std::uint64_t prev = 0;
  for (;;) {
    usleep(250000);
    const std::uint64_t now =
        g_ndk_downcall_count.load(std::memory_order_relaxed);
    log::i(kTag, "ndk down-calls: +{} (total {}) in 250ms = {}/s", now - prev,
           now, (now - prev) * 4);
    prev = now;
  }
  return nullptr;
}
void maybe_start_callprof_logger() {
  if (!ndk_callprof())
    return;
  static std::atomic<bool> armed{false};
  if (armed.exchange(true))
    return;
  pthread_t t;
  if (pthread_create(&t, nullptr, callprof_logger, nullptr) == 0) {
    pthread_detach(t);
    log::i(kTag, "ACL_NDK_CALLPROF: JNI down-call profiler armed");
  }
}

// How many 8-byte STACK argument slots a native with this JNI signature
// receives, on the x86_64 SysV ABI, so the down-call trampoline copies only
// what it must (register-only natives — the JNI norm, incl. libGDX's per-pixel
// Pixmap ops — get 0). The native is called as (JNIEnv*, jclass/jobject,
// <args>): the first 6 INTEGER/pointer args go in registers, the first 8
// FLOAT/DOUBLE in xmm; the rest spill to the stack in declaration order. Arrays
// and objects are one pointer (integer) arg; long is one integer slot. Returns
// an EVEN count (16-byte call alignment). Without a signature it is
// kDowncallUnknownSlots: more than most natives have, and copying too many is
// harmless, as they are read from the caller's own stack.
//
// A Java method has at most 255 argument slots (JVMS 4.3.3), so
// kDowncallMaxSlots holds any signature. Facebook's HTTPClient has a native
// with 73 arguments.
constexpr int kDowncallUnknownSlots = 32;
constexpr int kDowncallMaxSlots = 254;
int downcall_stack_slots(const char* sig) {
  if (sig == nullptr)
    return kDowncallUnknownSlots;
  int int_args = 2;  // JNIEnv*, jclass/jobject
  int flt_args = 0;
  const char* p = sig;
  if (*p == '(')
    ++p;
  for (; *p != '\0' && *p != ')';) {
    switch (*p) {
      case 'F':
      case 'D':
        ++flt_args;
        ++p;
        break;   // float / double -> xmm
      case 'L':  // object -> pointer (integer)
        ++int_args;
        while (*p != '\0' && *p != ';')
          ++p;
        if (*p == ';')
          ++p;
        break;
      case '[':  // array -> one pointer, whatever the element
        ++int_args;
        ++p;
        while (*p == '[')
          ++p;  // multi-dim
        if (*p == 'L') {
          while (*p != '\0' && *p != ';')
            ++p;
          if (*p == ';')
            ++p;
        } else if (*p != '\0')
          ++p;  // primitive element type char
        break;
      default:
        ++int_args;
        ++p;
        break;  // I Z B C S J -> one integer slot
    }
  }
  const int istk = int_args > 6 ? int_args - 6 : 0;
  const int fstk = flt_args > 8 ? flt_args - 8 : 0;
  int slots = istk + fstk;
  slots =
      (slots + 1) &
      ~1;  // round up to even so the trampoline's `call` stays 16-byte aligned
  if (slots > kDowncallMaxSlots)
    slots = kDowncallMaxSlots;
  return slots;
}

#if defined(__x86_64__)
// Down-call trampoline: ART invokes a registered native under GLIBC %fs, but
// the native is bionic code expecting bionic %fs + a wrapped JNIEnv. We emit,
// per native, a tiny stub that gives the calling thread its wrapped env, swaps
// to that thread's bionic %fs (wrfsbase — no register clobber, FSGSBASE), calls
// the real native, swaps back, returns. Signature-agnostic for
// register-argument natives (no stack args) — the JNI norm; a stack-arg native
// would need arg copying (TODO).
//
// Everything it touches is per-thread, and read while still on the caller's
// glibc %fs (the only point where that thread's TLS is reachable):
//   - the caller's glibc %fs, via rdfsbase, stashed on the stack. Restoring a
//   constant would
//     detach any other caller from its own TLS.
//   - the thread's bionic TCB from t_bionic_fs. Zero means never attached:
//   attach it now, via the
//     thunk above, rather than borrowing another thread's TCB.
//   - the thread's wrapped env (t_wrap_env), pointed at the real JNIEnv ART
//   just passed in %rdi.
//     A JNIEnv belongs to one thread, so this cannot be a global.
// Only %rax/%r10/%r11 are clobbered: all caller-saved, none an argument
// register, and %al carries no varargs count (JNI natives are not variadic).
//
// A @CriticalNative (`critical`) is called with its own arguments alone, no
// JNIEnv and no class, so nothing is put in %rdi. downcall_stack_slots counts
// the two it does not have, and may copy more than it needs.
void* make_downcall(void* real_native, int stack_slots, bool critical) {
  auto* p = static_cast<unsigned char*>(
      ::mmap(nullptr, kPage, PROT_READ | PROT_WRITE | PROT_EXEC,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (p == MAP_FAILED)
    return nullptr;
  std::size_t o = 0;
  auto emit = [&](std::initializer_list<unsigned char> b) {
    for (unsigned char x : b)
      p[o++] = x;
  };
  auto imm64 = [&](std::uint64_t v) {
    std::memcpy(p + o, &v, 8);
    o += 8;
  };
  auto imm32 = [&](std::int32_t v) {
    std::memcpy(p + o, &v, 4);
    o += 4;
  };
  // Frame-pointer trampoline that FORWARDS up to kStackSlots stack arguments: a
  // JNI native with >6 integer args (env + class/this + >4 user args) passes
  // the extras on the stack — e.g. libGDX's Matrix4.prj(float[], float[], int
  // offset, int numVecs, int stride) has `stride` on the stack, and Flutter's
  // FlutterJNI.nativeSetViewportMetrics (sig
  // (JFIIIIIIIIIIIIIII[I[I[IIIIIIIII)V) has 29 params: after
  // env+class+long+float and the first 3 ints in registers, 12 ints + 3 int[]
  // pointers
  // + 9 trailing ints = 24 integer args sit on the stack — the last of which
  // are the four displayCornerRadius* values. Copying too few leaves those
  // reading uninitialized stack (Flutter's dart:ui then rejects the garbage
  // corner radii as "not all set or all unset"). The trampoline's own return
  // address sits between the native's frame and those args, so we rebuild the
  // args below a fresh call. Entry: %rsp ≡ 8 (mod 16), [rsp]=ret, stack args at
  // [rsp+8+8k]. Copying kStackSlots (even, so the call stays 16-aligned) covers
  // up to 6+kStackSlots integer args; natives with fewer just copy unused slots
  // (harmless reads of the caller's own stack, always mapped — it is ART's
  // frame). The caller passes the exact even slot count from the JNI signature
  // (downcall_stack_slots) — 0 for the register-only norm, so a per-pixel
  // getPixel/setPixel loop pays no copy — and kDowncallUnknownSlots for the
  // by-name path that has no signature. Must be EVEN and <= kDowncallMaxSlots
  // (downcall_stack_slots guarantees both).
  const int kStackSlots =
      (stack_slots < 0 || stack_slots > kDowncallMaxSlots || (stack_slots & 1))
          ? kDowncallUnknownSlots
          : stack_slots;
  emit({0x55});              // push %rbp        (save ART's rbp; rsp ≡ 0)
  emit({0x48, 0x89, 0xE5});  // mov %rsp,%rbp    ([rbp+8]=ret, [rbp+16+8k]=args)
  if (ndk_callprof()) {      // ACL_NDK_CALLPROF: count this down-call (r10 free
                             // here)
    emit({0x49, 0xBA});
    imm64(reinterpret_cast<std::uintptr_t>(
        &g_ndk_downcall_count));     // movabs cnt,%r10
    emit({0xF0, 0x49, 0xFF, 0x02});  // lock incq (%r10)
  }
  emit({0x64, 0x4C, 0x8B, 0x1C, 0x25});  // mov %fs:disp32,%r11  (this thread's
  imm32(static_cast<std::int32_t>(
      g_tls_disp));          //   bionic TCB, or 0 = unattached)
  emit({0x4D, 0x85, 0xDB});  // test %r11,%r11
  emit({0x75, 0x10});        // jnz +16 (over the attach call)
  emit({0x49, 0xBB});
  imm64(reinterpret_cast<std::uintptr_t>(&acl_ndk_attach_thunk));
  emit({0x41, 0xFF, 0xD3});  // call *%r11 (preserves the arg regs; rsp ≡ 0)
  emit({0x49, 0x89, 0xC3});  // mov %rax,%r11  (this thread's TCB)
  // Still on glibc %fs: point this thread's wrapped env at the real JNIEnv in
  // %rdi, and pass it.
  if (!critical) {
    emit({0xF3, 0x48, 0x0F, 0xAE,
          0xC0});  // rdfsbase %rax   (glibc thread pointer)
    emit({0x48, 0x8D, 0x80});
    imm32(static_cast<std::int32_t>(g_wrap_disp));  // lea disp32(%rax),%rax
    emit({0x49, 0xBA});
    imm64(reinterpret_cast<std::uintptr_t>(&g_env_tbl));  // mov $env_tbl,%r10
    emit({0x4C, 0x89, 0x10});        // mov %r10,0(%rax)  wrap.functions
    emit({0x48, 0x89, 0x78, 0x08});  // mov %rdi,8(%rax)  wrap.real = ART's env
    emit({0x48, 0x89, 0xC7});        // mov %rax,%rdi     arg0 = &t_wrap_env
  }
  // Copy the stack slots in reverse (slotN..slot0) so the native sees them just
  // above its return address. rbp-relative; plain memory, %fs-agnostic. rsp
  // stays ≡ 0 (even push count). disp32 form (ModRM 0x85), since 0x10+8k
  // exceeds the signed disp8 range once k > 13.
  for (int k = kStackSlots - 1; k >= 0; --k) {
    emit({0x48, 0x8B, 0x85});
    imm32(0x10 + 8 * k);  // mov 0x10+8k(%rbp),%rax  (disp32)
    emit({0x50});         // push %rax
  }
  emit({0xF3, 0x49, 0x0F, 0xAE,
        0xD3});  // wrfsbase %r11  (-> this thread's bionic)
  emit({0x49, 0xBB});
  imm64(reinterpret_cast<std::uintptr_t>(real_native));  // mov $real,%r11
  emit(
      {0x41, 0xFF, 0xD3});  // call *%r11     (native: stack args at [rsp+8+8k])
  // Epilogue: drop the copied args, recover THIS thread's glibc %fs from the
  // pairing (not a stack save — that would have shifted the args), restore
  // ART's rbp, return. Clobbers only r10/r11/rbp, never the native's return in
  // rax/rdx/xmm0-1.
  emit({0x48, 0x89, 0xEC});              // mov %rbp,%rsp
  emit({0xF3, 0x49, 0x0F, 0xAE, 0xC2});  // rdfsbase %r10  (current bionic %fs)
  emit({0x49, 0xBB});
  imm64(reinterpret_cast<std::uintptr_t>(g_fs_pairs));  // mov $g_fs_pairs,%r11
  const std::size_t scan = o;
  emit({0x4D, 0x39, 0x13});        // .scan: cmp %r10,(%r11)  (bionic_fs match?)
  emit({0x74, 0x06});              // je .found (+6, over add+jmp)
  emit({0x49, 0x83, 0xC3, 0x10});  // add $0x10,%r11  (sizeof FsPair)
  const int back = static_cast<int>(scan) - static_cast<int>(o + 2);
  emit({0xEB, static_cast<unsigned char>(
                  back)});  // jmp .scan  (thread is attached: match sure)
  emit({0x4D, 0x8B, 0x5B, 0x08});  // .found: mov 0x8(%r11),%r11  (glibc_fs)
  emit({0xF3, 0x49, 0x0F, 0xAE,
        0xD3});  // wrfsbase %r11  (-> caller's glibc %fs)
  emit({0x5D});  // pop %rbp
  emit({0xC3});  // ret
  __builtin___clear_cache(reinterpret_cast<char*>(p),
                          reinterpret_cast<char*>(p + o));
  return p;
}
#else  // arm64
// ── The arm64 down-call ──────────────────────────────────────────────────
// ART calls a native through a stub of five words: it loads the native's
// address and jumps to acl_ndk_downcall_common, which every native shares.
// The common code swaps to the thread's bionic thread pointer, calls the
// native and swaps back.
//
// The native's arguments are not touched and the stack pointer is the one ART
// called with, so arguments ART passed on the stack are where the native looks
// for them; nothing is copied. The return address and the glibc thread
// pointer cannot go on the stack for that reason. They go in a small stack
// beside it (DowncallBlock) in the glibc TLS the thread runs on. The return
// path, on the bionic thread pointer, finds the block through
// TLS_SLOT_ART_THREAD_SELF: a slot bionic keeps for ART, which is free here
// because ART is not a bionic program. Every call writes the slot, so a thread
// that attaches again on another donor's glibc thread pointer uses that
// donor's block and not the one it left. A native that calls back into Java,
// which calls another native, nests in the block.
//
// A native that leaves by longjmp or pthread_exit does not pop its entry.
//
// Only x9 to x17 are used: the registers a caller may not rely on across a
// call. x8, the indirect result register, is left alone.
#if ACL_BIONIC_OFFSETS_AVAILABLE
#define ACL_NDK_DOWNCALL_DEPTH 128
struct DowncallBlock {
  std::uintptr_t depth;  // entries in use
  std::uintptr_t pad;
  // Return address, glibc thread pointer.
  std::uintptr_t entries[2 * ACL_NDK_DOWNCALL_DEPTH];
};
static_assert(offsetof(DowncallBlock, depth) == 0 &&
                  offsetof(DowncallBlock, entries) == 16,
              "acl_ndk_downcall_common reads depth at 0 and entries at 16");
// Zero to begin with and never constructed, so the common code can use it
// without a first-use check.
thread_local DowncallBlock t_downcall_block;

// Outside the unnamed namespace: GCC up to 15 gives a variable declared
// `extern "C"` inside one internal linkage and a mangled name, and the
// assembly below, which names these by their C names, does not link. (Clang
// and GCC 16 use the C name there; functions get it from all of them.)
}  // namespace
extern "C" {
// Read by acl_ndk_downcall_common, which cannot name what is in the anonymous
// namespace: the distance from the glibc thread pointer to t_bionic_fs, to
// t_wrap_env and to t_downcall_block, and the wrapped JNIEnv's function table.
__attribute__((visibility("hidden"))) std::int64_t acl_ndk_tls_disp = 0;
__attribute__((visibility("hidden"))) std::int64_t acl_ndk_wrap_disp = 0;
__attribute__((visibility("hidden"))) std::int64_t acl_ndk_block_disp = 0;
__attribute__((visibility("hidden"))) const void* acl_ndk_env_tbl_ptr = nullptr;

// More natives nested on one thread than the block holds. Reached on the
// glibc thread pointer, before the swap.
[[noreturn]] __attribute__((visibility("hidden"))) void
acl_ndk_downcall_overflow() {
  log::e(kTag, "native calls nested deeper than {} on one thread",
         ACL_NDK_DOWNCALL_DEPTH);
  std::abort();
}
}  // extern "C"
namespace {

#define ACL_NDK_STR2(x) #x
#define ACL_NDK_STR(x) ACL_NDK_STR2(x)
#define ACL_NDK_BLOCK_SLOT \
  "#(" ACL_NDK_STR(ACL_BIONIC_TLS_SLOT_ART_THREAD_SELF_) "*8)"
asm(R"(
    .text
    // For a @CriticalNative, which is called with its own arguments alone, no
    // JNIEnv and no class: as below, with x0 left as it is.
    .globl acl_ndk_downcall_critical
    .hidden acl_ndk_downcall_critical
    .type acl_ndk_downcall_critical,%function
acl_ndk_downcall_critical:
    hint  #34
    mov   x15, #1
    b     0f
    .size acl_ndk_downcall_critical,.-acl_ndk_downcall_critical
    .globl acl_ndk_downcall_common
    .hidden acl_ndk_downcall_common
    .type acl_ndk_downcall_common,%function
acl_ndk_downcall_common:
    // A landing pad: each native's stub reaches this with an indirect branch
    // (br x16). Where a4l is built with -mbranch-protection (Yocto does) its
    // text is mapped PROT_BTI, and a CPU with BTI (Armv8.5 and later) raises
    // SIGILL at an indirect branch to anything else. hint #34 is bti c, written
    // so that it assembles for any -march; it is a no-op where there is no BTI.
    hint  #34
    mov   x15, #0
0:
    // x17: the native. x0-x8, v0-v7 and the stack: its arguments.
    mrs   x9, tpidr_el0                    // glibc thread pointer
    adrp  x10, acl_ndk_tls_disp
    ldr   x10, [x10, :lo12:acl_ndk_tls_disp]
    ldr   x11, [x9, x10]                   // this thread's bionic one, or 0
    cbz   x11, 2f
1:
    cbnz  x15, 4f
    // The wrapped JNIEnv of this thread, around the real one in x0.
    adrp  x10, acl_ndk_wrap_disp
    ldr   x10, [x10, :lo12:acl_ndk_wrap_disp]
    add   x13, x9, x10
    adrp  x14, acl_ndk_env_tbl_ptr
    ldr   x14, [x14, :lo12:acl_ndk_env_tbl_ptr]
    str   x14, [x13]
    str   x0, [x13, #8]
    mov   x0, x13
4:
    // Remember where to go back to, and as what.
    adrp  x10, acl_ndk_block_disp
    ldr   x10, [x10, :lo12:acl_ndk_block_disp]
    add   x12, x9, x10                     // the block
    ldr   x13, [x12]
    cmp   x13, #)" ACL_NDK_STR(ACL_NDK_DOWNCALL_DEPTH) R"(
    b.hs  3f
    add   x14, x12, x13, lsl #4
    stp   x30, x9, [x14, #16]
    add   x13, x13, #1
    str   x13, [x12]
    str   x12, [x11, )" ACL_NDK_BLOCK_SLOT R"(]
    msr   tpidr_el0, x11
    blr   x17
    // x0, x1 and v0-v3 are the native's result from here on.
    mrs   x9, tpidr_el0
    ldr   x12, [x9, )" ACL_NDK_BLOCK_SLOT R"(]
    ldr   x13, [x12]
    sub   x13, x13, #1
    str   x13, [x12]
    add   x14, x12, x13, lsl #4
    ldp   x30, x10, [x14, #16]
    msr   tpidr_el0, x10
    ret
2:
    // First native on this thread: attach it. Every argument register is kept.
    sub   sp, sp, #0xE0
    stp   q0, q1, [sp, #0x00]
    stp   q2, q3, [sp, #0x20]
    stp   q4, q5, [sp, #0x40]
    stp   q6, q7, [sp, #0x60]
    stp   x0, x1, [sp, #0x80]
    stp   x2, x3, [sp, #0x90]
    stp   x4, x5, [sp, #0xA0]
    stp   x6, x7, [sp, #0xB0]
    stp   x8, x17, [sp, #0xC0]
    stp   x30, x15, [sp, #0xD0]
    bl    acl_ndk_attach_now
    mov   x11, x0
    ldp   q0, q1, [sp, #0x00]
    ldp   q2, q3, [sp, #0x20]
    ldp   q4, q5, [sp, #0x40]
    ldp   q6, q7, [sp, #0x60]
    ldp   x0, x1, [sp, #0x80]
    ldp   x2, x3, [sp, #0x90]
    ldp   x4, x5, [sp, #0xA0]
    ldp   x6, x7, [sp, #0xB0]
    ldp   x8, x17, [sp, #0xC0]
    ldp   x30, x15, [sp, #0xD0]
    add   sp, sp, #0xE0
    mrs   x9, tpidr_el0
    b     1b
3:
    bl    acl_ndk_downcall_overflow
    .size acl_ndk_downcall_common,.-acl_ndk_downcall_common
)");
extern "C" void acl_ndk_downcall_common();
extern "C" void acl_ndk_downcall_critical();

// The stub ART is given for one native: load its address, go to the common
// code. The stack slot count is x86_64's concern.
void* make_downcall(void* real_native, int stack_slots, bool critical) {
  (void)stack_slots;
  const std::size_t page = boot_page();
  auto* p = static_cast<std::uint32_t*>(
      ::mmap(nullptr, page, PROT_READ | PROT_WRITE | PROT_EXEC,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (p == MAP_FAILED)
    return nullptr;
  p[0] = 0x58000071;  // ldr x17, .+12   (the native)
  p[1] = 0x58000090;  // ldr x16, .+16   (the common code)
  p[2] = 0xD61F0200;  // br  x16
  const std::uintptr_t words[2] = {
      reinterpret_cast<std::uintptr_t>(real_native),
      reinterpret_cast<std::uintptr_t>(critical ? &acl_ndk_downcall_critical
                                                : &acl_ndk_downcall_common)};
  std::memcpy(p + 3, words, sizeof(words));
  __builtin___clear_cache(reinterpret_cast<char*>(p),
                          reinterpret_cast<char*>(p + 7));
  return p;
}
#else
// The block's slot is one of the measured offsets.
void* make_downcall(void*, int, bool) {
  return nullptr;
}
#endif
#endif

// Whether ART calls the method as a @CriticalNative. ART marks one in the
// access flags that java.lang.reflect keeps, and only a static native with no
// objects in its signature can be one, so the rest are not looked up. The
// lookup does not initialize the class, as GetStaticMethodID would.
bool is_critical_native(JNIEnv* env,
                        jclass cls,
                        const char* name,
                        const char* sig) {
  if (name == nullptr || sig == nullptr)
    return false;
  if (*sig == '!')  // the old mark of a fast native, which ART skips too
    ++sig;
  const std::string_view s(sig);
  const std::size_t close = s.find(')');
  if (s.empty() || s[0] != '(' || close == std::string_view::npos ||
      s.find_first_of("L[") != std::string_view::npos)
    return false;
  // The probe's stand-in for ART has a partial function table.
  const auto* f = env->functions;
  if (f->PushLocalFrame == nullptr || f->CallObjectMethodA == nullptr ||
      f->NewObjectArray == nullptr || f->GetStaticObjectField == nullptr ||
      f->ExceptionCheck == nullptr || f->ExceptionCheck(env))
    return false;
  if (env->PushLocalFrame(16) != JNI_OK) {
    env->ExceptionClear();
    return false;
  }
  const auto flags = [&]() -> jint {
    jclass class_cls = env->FindClass("java/lang/Class");
    jclass executable = env->FindClass("java/lang/reflect/Executable");
    if (class_cls == nullptr || executable == nullptr)
      return 0;
    const jmethodID get = env->GetMethodID(
        class_cls, "getDeclaredMethod",
        "(Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;");
    const jfieldID access = env->GetFieldID(executable, "accessFlags", "I");
    if (get == nullptr || access == nullptr)
      return 0;
    const auto count = static_cast<jsize>(close - 1);
    jobjectArray params = env->NewObjectArray(count, class_cls, nullptr);
    if (params == nullptr)
      return 0;
    for (jsize i = 0; i < count; ++i) {
      const char* box = nullptr;
      switch (s[static_cast<std::size_t>(i) + 1]) {
        case 'Z':
          box = "java/lang/Boolean";
          break;
        case 'B':
          box = "java/lang/Byte";
          break;
        case 'C':
          box = "java/lang/Character";
          break;
        case 'S':
          box = "java/lang/Short";
          break;
        case 'I':
          box = "java/lang/Integer";
          break;
        case 'J':
          box = "java/lang/Long";
          break;
        case 'F':
          box = "java/lang/Float";
          break;
        case 'D':
          box = "java/lang/Double";
          break;
        default:
          return 0;
      }
      jclass b = env->FindClass(box);
      const jfieldID type =
          b != nullptr ? env->GetStaticFieldID(b, "TYPE", "Ljava/lang/Class;")
                       : nullptr;
      if (type == nullptr)
        return 0;
      jobject primitive = env->GetStaticObjectField(b, type);
      env->SetObjectArrayElement(params, i, primitive);
      env->DeleteLocalRef(primitive);
      env->DeleteLocalRef(b);
    }
    jstring jname = env->NewStringUTF(name);
    if (jname == nullptr)
      return 0;
    jvalue args[2];
    args[0].l = jname;
    args[1].l = params;
    jobject method = env->CallObjectMethodA(cls, get, args);
    if (env->ExceptionCheck() || method == nullptr)
      return 0;
    return env->GetIntField(method, access);
  }();
  // No such method: RegisterNatives says so.
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->PopLocalFrame(nullptr);
  return is_critical_native_flags(flags);
}

// What a JNI_OnLoad explicitly bound, so later name resolution can leave those
// methods alone (see BionicRuntime::was_registered). Global refs: these outlive
// the JNI_OnLoad call's local frame.
struct Registered {
  jobject cls;  // global ref
  std::string name, sig;
};
// An app loads libraries on several threads at once, and each JNI_OnLoad
// registers here. Unguarded, two push_backs grew the vector together and freed
// its old storage twice: glibc aborted with "double free or corruption (out)"
// in WhatsApp's start, once in the launches watched.
std::mutex g_registered_mu;
std::vector<Registered> g_registered;  // guarded by g_registered_mu

jint JNICALL w_RegisterNatives(JNIEnv* e,
                               jclass c,
                               const JNINativeMethod* m,
                               jint n) {
  R();
  ToGlibc g;  // glibc %fs for the host allocator + the real RegisterNatives
  std::vector<JNINativeMethod> wrapped(m, m + n);
  // ART calls the trampoline, not the raw native. Size each trampoline's
  // stack-arg copy to the method's JNI signature (downcall_stack_slots) —
  // register-only natives (the norm) copy nothing, cutting the per-call cost
  // that dominates JNI-heavy paths (e.g. libGDX's millions of per-pixel Pixmap
  // calls).
  for (auto& wm : wrapped)
    wm.fnPtr = make_downcall(wm.fnPtr, downcall_stack_slots(wm.signature),
                             is_critical_native(r, c, wm.name, wm.signature));
  const jint rc = RF->RegisterNatives(r, c, wrapped.data(), n);
  static const bool diag = std::getenv("ACL_NDK_JNI_DIAG") != nullptr;
  if (diag) {
    if (RF->ExceptionCheck != nullptr && RF->ExceptionCheck(r)) {
      log::w(kTag,
             "jni RegisterNatives(n={}, first={}) -> rc={} + PENDING EXCEPTION",
             n, (n > 0 && m[0].name) ? m[0].name : "?", rc);
      RF->ExceptionDescribe(r);
    } else {
      log::i(kTag, "jni RegisterNatives(n={}, first={}) -> rc={}", n,
             (n > 0 && m[0].name) ? m[0].name : "?", rc);
    }
  }
  // Record what the lib explicitly bound, so name resolution won't overwrite it
  // (was_registered). NewGlobalRef is always present on a real VM; tolerate a
  // partial env (the probe's fake ART) rather than crashing on a null slot —
  // nothing name-binds against that env anyway.
  if (rc == JNI_OK && RF->NewGlobalRef != nullptr) {
    // The refs are made outside the lock: only the list needs it.
    std::vector<Registered> added;
    added.reserve(static_cast<std::size_t>(n > 0 ? n : 0));
    for (jint i = 0; i < n; ++i)
      added.push_back({RF->NewGlobalRef(r, c), m[i].name ? m[i].name : "",
                       m[i].signature ? m[i].signature : ""});
    const std::lock_guard<std::mutex> lock(g_registered_mu);
    g_registered.insert(g_registered.end(),
                        std::make_move_iterator(added.begin()),
                        std::make_move_iterator(added.end()));
  }
  return rc;
}

// NewObject varargs family (forwards varargs through NewObjectV).
jobject JNICALL w_NewObject(JNIEnv* e, jclass c, jmethodID m, ...) {
  R();
  va_list a;
  va_start(a, m);
  ToGlibc g;
  jobject x = RF->NewObjectV(r, c, m, a);
  va_end(a);
  return x;
}
jobject JNICALL w_NewObjectV(JNIEnv* e, jclass c, jmethodID m, va_list a) {
  R();
  ToGlibc g;
  return RF->NewObjectV(r, c, m, a);
}
jobject JNICALL w_NewObjectA(JNIEnv* e,
                             jclass c,
                             jmethodID m,
                             const jvalue* a) {
  R();
  ToGlibc g;
  return RF->NewObjectA(r, c, m, a);
}

// Call<T>Method value families (varargs -> ...V). One macro instantiation per
// return type.
#define CALL_T(RET, T)                                                         \
  RET JNICALL w_Call##T##Method(JNIEnv* e, jobject o, jmethodID m, ...) {      \
    R();                                                                       \
    va_list a;                                                                 \
    va_start(a, m);                                                            \
    ToGlibc g;                                                                 \
    RET x = RF->Call##T##MethodV(r, o, m, a);                                  \
    va_end(a);                                                                 \
    return x;                                                                  \
  }                                                                            \
  RET JNICALL w_Call##T##MethodV(JNIEnv* e, jobject o, jmethodID m,            \
                                 va_list a) {                                  \
    R();                                                                       \
    ToGlibc g;                                                                 \
    return RF->Call##T##MethodV(r, o, m, a);                                   \
  }                                                                            \
  RET JNICALL w_Call##T##MethodA(JNIEnv* e, jobject o, jmethodID m,            \
                                 const jvalue* a) {                            \
    R();                                                                       \
    ToGlibc g;                                                                 \
    return RF->Call##T##MethodA(r, o, m, a);                                   \
  }                                                                            \
  RET JNICALL w_CallNonvirtual##T##Method(JNIEnv* e, jobject o, jclass c,      \
                                          jmethodID m, ...) {                  \
    R();                                                                       \
    va_list a;                                                                 \
    va_start(a, m);                                                            \
    ToGlibc g;                                                                 \
    RET x = RF->CallNonvirtual##T##MethodV(r, o, c, m, a);                     \
    va_end(a);                                                                 \
    return x;                                                                  \
  }                                                                            \
  RET JNICALL w_CallNonvirtual##T##MethodV(JNIEnv* e, jobject o, jclass c,     \
                                           jmethodID m, va_list a) {           \
    R();                                                                       \
    ToGlibc g;                                                                 \
    return RF->CallNonvirtual##T##MethodV(r, o, c, m, a);                      \
  }                                                                            \
  RET JNICALL w_CallNonvirtual##T##MethodA(JNIEnv* e, jobject o, jclass c,     \
                                           jmethodID m, const jvalue* a) {     \
    R();                                                                       \
    ToGlibc g;                                                                 \
    return RF->CallNonvirtual##T##MethodA(r, o, c, m, a);                      \
  }                                                                            \
  RET JNICALL w_CallStatic##T##Method(JNIEnv* e, jclass c, jmethodID m, ...) { \
    R();                                                                       \
    va_list a;                                                                 \
    va_start(a, m);                                                            \
    ToGlibc g;                                                                 \
    RET x = RF->CallStatic##T##MethodV(r, c, m, a);                            \
    va_end(a);                                                                 \
    return x;                                                                  \
  }                                                                            \
  RET JNICALL w_CallStatic##T##MethodV(JNIEnv* e, jclass c, jmethodID m,       \
                                       va_list a) {                            \
    R();                                                                       \
    ToGlibc g;                                                                 \
    return RF->CallStatic##T##MethodV(r, c, m, a);                             \
  }                                                                            \
  RET JNICALL w_CallStatic##T##MethodA(JNIEnv* e, jclass c, jmethodID m,       \
                                       const jvalue* a) {                      \
    R();                                                                       \
    ToGlibc g;                                                                 \
    return RF->CallStatic##T##MethodA(r, c, m, a);                             \
  }
// One macro invocation per type, kept as a table. clang-format repacks these
// lists onto shared lines and does not reach a fixed point doing it, so a
// format gate would never converge here.
// clang-format off
CALL_T(jobject, Object) CALL_T(jboolean, Boolean) CALL_T(jbyte, Byte) CALL_T(jchar, Char)
CALL_T(jshort, Short) CALL_T(jint, Int) CALL_T(jlong, Long) CALL_T(jfloat, Float) CALL_T(jdouble, Double)
    // clang-format on

    // Call void family (explicit — no return value).
    void JNICALL w_CallVoidMethod(JNIEnv* e, jobject o, jmethodID m, ...) {
  R();
  va_list a;
  va_start(a, m);
  ToGlibc g;
  RF->CallVoidMethodV(r, o, m, a);
  va_end(a);
}
void JNICALL w_CallVoidMethodV(JNIEnv* e, jobject o, jmethodID m, va_list a) {
  R();
  ToGlibc g;
  RF->CallVoidMethodV(r, o, m, a);
}
void JNICALL w_CallVoidMethodA(JNIEnv* e,
                               jobject o,
                               jmethodID m,
                               const jvalue* a) {
  R();
  ToGlibc g;
  RF->CallVoidMethodA(r, o, m, a);
}
void JNICALL
w_CallNonvirtualVoidMethod(JNIEnv* e, jobject o, jclass c, jmethodID m, ...) {
  R();
  va_list a;
  va_start(a, m);
  ToGlibc g;
  RF->CallNonvirtualVoidMethodV(r, o, c, m, a);
  va_end(a);
}
void JNICALL w_CallNonvirtualVoidMethodV(JNIEnv* e,
                                         jobject o,
                                         jclass c,
                                         jmethodID m,
                                         va_list a) {
  R();
  ToGlibc g;
  RF->CallNonvirtualVoidMethodV(r, o, c, m, a);
}
void JNICALL w_CallNonvirtualVoidMethodA(JNIEnv* e,
                                         jobject o,
                                         jclass c,
                                         jmethodID m,
                                         const jvalue* a) {
  R();
  ToGlibc g;
  RF->CallNonvirtualVoidMethodA(r, o, c, m, a);
}
void JNICALL w_CallStaticVoidMethod(JNIEnv* e, jclass c, jmethodID m, ...) {
  R();
  va_list a;
  va_start(a, m);
  ToGlibc g;
  RF->CallStaticVoidMethodV(r, c, m, a);
  va_end(a);
}
void JNICALL w_CallStaticVoidMethodV(JNIEnv* e,
                                     jclass c,
                                     jmethodID m,
                                     va_list a) {
  R();
  ToGlibc g;
  RF->CallStaticVoidMethodV(r, c, m, a);
}
void JNICALL w_CallStaticVoidMethodA(JNIEnv* e,
                                     jclass c,
                                     jmethodID m,
                                     const jvalue* a) {
  R();
  ToGlibc g;
  RF->CallStaticVoidMethodA(r, c, m, a);
}

// Get/Set<T>Field (instance + static).
#define FIELD_T(CT, T)                                                        \
  CT JNICALL w_Get##T##Field(JNIEnv* e, jobject o, jfieldID f) {              \
    R();                                                                      \
    ToGlibc g;                                                                \
    return RF->Get##T##Field(r, o, f);                                        \
  }                                                                           \
  void JNICALL w_Set##T##Field(JNIEnv* e, jobject o, jfieldID f, CT v) {      \
    R();                                                                      \
    ToGlibc g;                                                                \
    RF->Set##T##Field(r, o, f, v);                                            \
  }                                                                           \
  CT JNICALL w_GetStatic##T##Field(JNIEnv* e, jclass c, jfieldID f) {         \
    R();                                                                      \
    ToGlibc g;                                                                \
    return RF->GetStatic##T##Field(r, c, f);                                  \
  }                                                                           \
  void JNICALL w_SetStatic##T##Field(JNIEnv* e, jclass c, jfieldID f, CT v) { \
    R();                                                                      \
    ToGlibc g;                                                                \
    RF->SetStatic##T##Field(r, c, f, v);                                      \
  }
// One macro invocation per type, kept as a table. clang-format repacks these
// lists onto shared lines and does not reach a fixed point doing it, so a
// format gate would never converge here.
// clang-format off
FIELD_T(jobject, Object) FIELD_T(jboolean, Boolean) FIELD_T(jbyte, Byte) FIELD_T(jchar, Char)
FIELD_T(jshort, Short) FIELD_T(jint, Int) FIELD_T(jlong, Long) FIELD_T(jfloat, Float) FIELD_T(jdouble, Double)
// clang-format on

// Primitive array families.
#define ARR_T(CT, AT, T)                                                      \
  AT JNICALL w_New##T##Array(JNIEnv* e, jsize n) {                            \
    R();                                                                      \
    ToGlibc g;                                                                \
    return RF->New##T##Array(r, n);                                           \
  }                                                                           \
  CT* JNICALL w_Get##T##ArrayElements(JNIEnv* e, AT a, jboolean* c) {         \
    R();                                                                      \
    ToGlibc g;                                                                \
    return RF->Get##T##ArrayElements(r, a, c);                                \
  }                                                                           \
  void JNICALL w_Release##T##ArrayElements(JNIEnv* e, AT a, CT* el, jint m) { \
    R();                                                                      \
    ToGlibc g;                                                                \
    RF->Release##T##ArrayElements(r, a, el, m);                               \
  }                                                                           \
  void JNICALL w_Get##T##ArrayRegion(JNIEnv* e, AT a, jsize s, jsize l,       \
                                     CT* b) {                                 \
    R();                                                                      \
    ToGlibc g;                                                                \
    RF->Get##T##ArrayRegion(r, a, s, l, b);                                   \
  }                                                                           \
  void JNICALL w_Set##T##ArrayRegion(JNIEnv* e, AT a, jsize s, jsize l,       \
                                     const CT* b) {                           \
    R();                                                                      \
    ToGlibc g;                                                                \
    RF->Set##T##ArrayRegion(r, a, s, l, b);                                   \
  }
    // One macro invocation per type, kept as a table. clang-format repacks
    // these lists onto shared lines and does not reach a fixed point doing it,
    // so a format gate would never converge here.
    // clang-format off
ARR_T(jboolean, jbooleanArray, Boolean) ARR_T(jbyte, jbyteArray, Byte) ARR_T(jchar, jcharArray, Char)
ARR_T(jshort, jshortArray, Short) ARR_T(jint, jintArray, Int) ARR_T(jlong, jlongArray, Long)
ARR_T(jfloat, jfloatArray, Float) ARR_T(jdouble, jdoubleArray, Double)
    // clang-format on

    // GetJavaVM must hand back the WRAPPER vm so nested GetEnv keeps
    // trampolining.
    jint JNICALL w_GetJavaVM(JNIEnv*, JavaVM** vm) {
  *vm = reinterpret_cast<JavaVM*>(&g_wrap_vm);
  return JNI_OK;
}

// JavaVM (invoke interface) GetEnv: hand the bionic caller ITS OWN wrapped env.
jint JNICALL w_GetEnv(JavaVM* vm, void** out, jint ver) {
  WrapVM* w = reinterpret_cast<WrapVM*>(vm);
  // A thread a4l never paired to a glibc %fs is, by definition, not attached to
  // the VM — real JNI returns JNI_EDETACHED here (the caller then
  // AttachCurrentThread's or skips its JNI work). A bionic-spawned engine
  // thread (e.g. a Flutter worker/raster thread that has not received an ART
  // down-call) hits this. Check BEFORE ToGlibc, which would otherwise abort as
  // unattached.
  if (out != nullptr)
    *out = nullptr;
  if (glibc_fs_for(ndk_get_fs()) == 0)
    return JNI_EDETACHED;
  JNIEnv* tmp = nullptr;
  JNIEnv* wrapped = nullptr;
  {
    ToGlibc g;
    const jint rc = w->real->functions->GetEnv(
        w->real, reinterpret_cast<void**>(&tmp), ver);
    if (rc != JNI_OK) {
      if (out != nullptr)
        *out = nullptr;
      return rc;
    }
    // Fill THIS thread's wrap env with the real env just fetched. A thread that
    // obtains its JNIEnv via GetEnv (rather than an ART down-call, which the
    // trampoline fills) would otherwise get back &t_wrap_env with a stale/null
    // `.real`, and the first wrapper it calls (e.g. DeleteLocalRef)
    // dereferences null. YouTube's libelements JNI_OnLoad hit exactly this.
    // Mirrors AttachCurrentThread.
    // Not `&t_wrap_env`: that is a thread-pointer-relative address, and the
    // compiler may compute it after this scope, against BIONIC's TCB, which
    // hands the caller a JNIEnv that segfaults on first use (wrap_env_at).
    WrapEnv* const we = wrap_env_at(g.glibc_fs);
    we->functions = &g_env_tbl;
    we->real = tmp;
    wrapped = reinterpret_cast<JNIEnv*>(we);
  }
  if (out != nullptr)
    *out = wrapped;
  return JNI_OK;
}

// JavaVM AttachCurrentThread[AsDaemon]. A thread already paired to a glibc %fs
// (an ART thread that borrowed a bionic TCB via a down-call) can attach for
// real. A bionic-spawned engine thread that a4l never paired CANNOT yet: ART's
// AttachCurrentThreadInternal would run under bionic %fs and dereference a
// garbage Thread (SEGV). a4l has no per-thread glibc %fs+TLS+stack for such a
// thread to host an ART Thread on (the reverse of attach_current_thread; a real
// fix needs a glibc attach donor whose pthread stack bounds match this thread,
// so ART's GC scans the right stack -- see docs/ndk-scope.md). Fail the attach
// cleanly so the caller skips its JNI work on this thread, rather than
// crashing. Before this, a real app whose engine attaches such a thread (e.g.
// the flutter_gallery) SIGSEGV'd inside libart.
jint JNICALL w_AttachCurrentThread(JavaVM* vm, void** p_env, void* args) {
  WrapVM* w = reinterpret_cast<WrapVM*>(vm);
  if (p_env != nullptr)
    *p_env = nullptr;
  // Pair an unpaired bionic thread with a glibc attach-donor %fs, so ART's
  // AttachCurrentThreadInternal has a glibc TLS to host the Thread on instead
  // of SEGV'ing under bionic %fs. Pool exhaustion is the only failure (warned
  // once via a raw write -- log/fmt/malloc would themselves fault under bionic
  // %fs). After pairing, ToGlibc below finds the donor %fs.
  if (ensure_paired_glibc_fs() == 0) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      static const char m[] =
          "acl.ndk: W AttachCurrentThread: attach-donor pool exhausted; "
          "failing the attach\n";
      (void)syscall(SYS_write, 2, m, sizeof(m) - 1);
    }
    return JNI_ERR;
  }
  JNIEnv* wrapped = nullptr;
  {
    ToGlibc g;  // this thread's glibc %fs (its donor, or its real one if
                // already an ART thread)
    JNIEnv* tmp = nullptr;
    const jint rc = w->real->functions->AttachCurrentThread(
        w->real, reinterpret_cast<void**>(&tmp), args);
    if (rc != JNI_OK)
      return rc;
    WrapEnv* const we = wrap_env_at(g.glibc_fs);  // not &t_wrap_env
    we->functions = &g_env_tbl;
    we->real = tmp;
    wrapped = reinterpret_cast<JNIEnv*>(we);
  }
  if (p_env != nullptr)
    *p_env = wrapped;
  return JNI_OK;
}

// JavaVM DetachCurrentThread. A bionic thread that attached via
// w_AttachCurrentThread runs on its bionic %fs, but ART's DetachCurrentThread
// reads the ART Thread* out of GLIBC TLS — so it SEGVs under bionic %fs (seen
// as a crash in art::Runtime::DetachCurrentThread when a Chromium ThreadPool
// worker exits after JNI work). Swap to the thread's paired glibc donor %fs for
// the real detach, then restore. A native/ART thread (no bionic->glibc pairing)
// is already on glibc %fs — pass through.
jint JNICALL w_DetachCurrentThread(JavaVM* vm) {
  WrapVM* w = reinterpret_cast<WrapVM*>(vm);
  const std::uintptr_t cur = ndk_get_fs();
  const std::uintptr_t glibc =
      glibc_fs_for(cur);  // 0 => not a paired bionic thread
  if (glibc != 0) {
    ndk_set_fs(glibc);
    const jint rc = w->real->functions->DetachCurrentThread(w->real);
    // The donor goes back to the pool below, and its thread-locals go with it.
    // attach_current_thread caches this thread's bionic TCB in the donor's
    // t_bionic_fs, which is what the down-call trampoline reads. Left set, the
    // next thread to borrow this donor and take a native call from Java would
    // run that native on this thread's TCB: the wrong one, and by then
    // unpaired, so its first call back up aborts as unattached. Its wrapped
    // env is this thread's too.
    // By address from the donor's thread pointer, not by name (wrap_env_at).
    *bionic_fs_at(glibc) = 0;
    wrap_env_at(glibc)->real = nullptr;
    ndk_set_fs(cur);
    // Reclaim this thread's pairing + donor slot so a later bionic thread can
    // reuse them (Chromium's ThreadPool churns more threads over a session than
    // the pool holds; without this the pool leaks monotonically and a later
    // AttachCurrentThread fails -> Chromium CHECK aborts). Drop the pairing
    // first (per unregister_fs_pair's ordering), then free the donor. On the
    // detaching (owning) thread.
    unregister_fs_pair(cur);
    release_attach_donor_by_fs(glibc);
    return rc;
  }
  // A bionic thread with no pairing is not attached to the VM: it never was,
  // or it has detached already (a Unity worker detaches itself and again from
  // its thread's exit). ART answers JNI_ERR for such a thread; reached on
  // bionic's thread pointer, ART read its Thread from glibc's TLS there and
  // faulted, and Gems of War ended. Answered here.
  if (!is_glibc_fs(cur))
    return JNI_ERR;
  return w->real->functions->DetachCurrentThread(w->real);
}
}  // namespace

// The other way from acl_gl_run_on_donor: runs `fn` as the thread that has the
// GL donor on loan, for code under a GL call that calls into Java. Attached
// where it was, on the donor, ART took the donor's stack for the thread's: it
// ended the app (Spotify's animations), or was left with the wrong bounds. A
// thread attached here is detached again, as the app may end it without. False
// if `fn` was not run, when there is no thread pointer left to run it on.
extern "C" bool acl_gl_run_off_donor(void (*fn)(void*), void* arg) {
  const std::uintptr_t donor = ndk_get_fs();
  const std::uintptr_t bionic = bionic_fs_for_gl_donor(donor);
  if (bionic == 0 || g_wrap_vm.real == nullptr) {
    fn(arg);
    return true;
  }
  ndk_set_fs(bionic);
  const std::uintptr_t own = ensure_paired_glibc_fs();
  if (own == 0) {
    ndk_set_fs(donor);
    return false;
  }
  ndk_set_fs(own);
  void* env = nullptr;
  const bool attached = g_wrap_vm.real->functions->GetEnv(
                            g_wrap_vm.real, &env, JNI_VERSION_1_6) == JNI_OK;
  fn(arg);
  ndk_set_fs(bionic);
  if (!attached)
    w_DetachCurrentThread(reinterpret_cast<JavaVM*>(&g_wrap_vm));
  ndk_set_fs(donor);
  return true;
}
#else
extern "C" bool acl_gl_run_off_donor(void (*fn)(void*), void* arg) {
  fn(arg);
  return true;
}
#endif  // __x86_64__

JavaVM* BionicRuntime::wrapped_vm() const {
#if defined(__x86_64__) || defined(__aarch64__)
  return g_wrap_vm.real != nullptr ? reinterpret_cast<JavaVM*>(&g_wrap_vm)
                                   : nullptr;
#else
  return nullptr;
#endif
}

JNIEnv* BionicRuntime::wrap_env_for_this_thread(JNIEnv* real_env) {
#if defined(__x86_64__) || defined(__aarch64__)
  if (g_wrap_vm.real == nullptr || real_env == nullptr)
    return nullptr;
  t_wrap_env.functions = &g_env_tbl;
  t_wrap_env.real = real_env;
  return reinterpret_cast<JNIEnv*>(&t_wrap_env);
#else
  (void)real_env;
  return nullptr;
#endif
}

JavaVM* BionicRuntime::wrap_java_vm(JavaVM* real_vm, JNIEnv* real_env) {
#if defined(__x86_64__) || defined(__aarch64__)
  if (!real_vm || !real_env)
    return nullptr;
  // Parked glibc %fs donors for bionic threads that AttachCurrentThread later.
  // Spawned here, on the main (glibc) thread, so the donors are real glibc
  // threads with glibc TLS.
  ensure_attach_donor_pool();
  // This thread's wrapped env. JNI_OnLoad is driven directly by load_library
  // rather than through a down-call trampoline, so nothing else would have
  // filled it in for this thread. The trampoline addresses the slot off the
  // thread pointer, so record its fixed displacement too — measured here, on
  // this thread, under its glibc %fs.
  t_wrap_env.functions = &g_env_tbl;
  t_wrap_env.real = real_env;
  g_wrap_disp =
      static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(&t_wrap_env)) -
      static_cast<std::int64_t>(ndk_get_fs());
#if defined(__x86_64__)
  if (g_wrap_disp < INT32_MIN || g_wrap_disp > INT32_MAX) {
    log::e(kTag, "wrapped-env TLS displacement does not fit a disp32");
    return nullptr;
  }
#elif ACL_BIONIC_OFFSETS_AVAILABLE
  acl_ndk_wrap_disp = g_wrap_disp;
  acl_ndk_block_disp =
      static_cast<std::int64_t>(
          reinterpret_cast<std::uintptr_t>(&t_downcall_block)) -
      static_cast<std::int64_t>(ndk_get_fs());
  acl_ndk_env_tbl_ptr = &g_env_tbl;
#endif

  // The tables are every thread's, and every load comes through here: filled
  // again, they would hold ART's own functions for a moment, and a thread that
  // called one then ran ART under bionic's thread pointer. So once only.
  static std::once_flag tables_filled;
  std::call_once(tables_filled, [&] {
    g_env_tbl = *real_env->functions;  // start from the real table, then thunk
                                       // every slot below

#define S(N) g_env_tbl.N = w_##N
#define S_CALL(T)                \
  S(Call##T##Method);            \
  S(Call##T##MethodV);           \
  S(Call##T##MethodA);           \
  S(CallNonvirtual##T##Method);  \
  S(CallNonvirtual##T##MethodV); \
  S(CallNonvirtual##T##MethodA); \
  S(CallStatic##T##Method);      \
  S(CallStatic##T##MethodV);     \
  S(CallStatic##T##MethodA)
#define S_FIELD(T)        \
  S(Get##T##Field);       \
  S(Set##T##Field);       \
  S(GetStatic##T##Field); \
  S(SetStatic##T##Field)
#define S_ARR(T)                \
  S(New##T##Array);             \
  S(Get##T##ArrayElements);     \
  S(Release##T##ArrayElements); \
  S(Get##T##ArrayRegion);       \
  S(Set##T##ArrayRegion)

    S(GetVersion);
    S(DefineClass);
    S(FindClass);
    S(FromReflectedMethod);
    S(FromReflectedField);
    S(ToReflectedMethod);
    S(GetSuperclass);
    S(IsAssignableFrom);
    S(ToReflectedField);
    S(Throw);
    S(ThrowNew);
    S(ExceptionOccurred);
    S(ExceptionDescribe);
    S(ExceptionClear);
    S(FatalError);
    S(PushLocalFrame);
    S(PopLocalFrame);
    S(NewGlobalRef);
    S(DeleteGlobalRef);
    S(DeleteLocalRef);
    S(IsSameObject);
    S(NewLocalRef);
    S(EnsureLocalCapacity);
    S(AllocObject);
    S(NewObject);
    S(NewObjectV);
    S(NewObjectA);
    S(GetObjectClass);
    S(IsInstanceOf);
    S(GetMethodID);
    S(GetFieldID);
    S(GetStaticMethodID);
    S(GetStaticFieldID);
    S(NewString);
    S(GetStringLength);
    S(GetStringChars);
    S(ReleaseStringChars);
    S(NewStringUTF);
    S(GetStringUTFLength);
    S(GetStringUTFChars);
    S(ReleaseStringUTFChars);
    S(GetArrayLength);
    S(NewObjectArray);
    S(GetObjectArrayElement);
    S(SetObjectArrayElement);
    S(RegisterNatives);
    S(UnregisterNatives);
    S(MonitorEnter);
    S(MonitorExit);
    S(GetJavaVM);
    S(GetStringRegion);
    S(GetStringUTFRegion);
    S(GetPrimitiveArrayCritical);
    S(ReleasePrimitiveArrayCritical);
    S(GetStringCritical);
    S(ReleaseStringCritical);
    S(NewWeakGlobalRef);
    S(DeleteWeakGlobalRef);
    S(ExceptionCheck);
    S(NewDirectByteBuffer);
    S(GetDirectBufferAddress);
    S(GetDirectBufferCapacity);
    S(GetObjectRefType);
    S(CallVoidMethod);
    S(CallVoidMethodV);
    S(CallVoidMethodA);
    S(CallNonvirtualVoidMethod);
    S(CallNonvirtualVoidMethodV);
    S(CallNonvirtualVoidMethodA);
    S(CallStaticVoidMethod);
    S(CallStaticVoidMethodV);
    S(CallStaticVoidMethodA);
    S_CALL(Object);
    S_CALL(Boolean);
    S_CALL(Byte);
    S_CALL(Char);
    S_CALL(Short);
    S_CALL(Int);
    S_CALL(Long);
    S_CALL(Float);
    S_CALL(Double);
    S_FIELD(Object);
    S_FIELD(Boolean);
    S_FIELD(Byte);
    S_FIELD(Char);
    S_FIELD(Short);
    S_FIELD(Int);
    S_FIELD(Long);
    S_FIELD(Float);
    S_FIELD(Double);
    S_ARR(Boolean);
    S_ARR(Byte);
    S_ARR(Char);
    S_ARR(Short);
    S_ARR(Int);
    S_ARR(Long);
    S_ARR(Float);
    S_ARR(Double);
#undef S
#undef S_CALL
#undef S_FIELD
#undef S_ARR

    g_vm_tbl = *real_vm->functions;
    g_vm_tbl.GetEnv = w_GetEnv;
    g_vm_tbl.AttachCurrentThread = w_AttachCurrentThread;
    g_vm_tbl.AttachCurrentThreadAsDaemon = w_AttachCurrentThread;
    g_vm_tbl.DetachCurrentThread = w_DetachCurrentThread;
    g_wrap_vm.functions = &g_vm_tbl;
    g_wrap_vm.real = real_vm;
  });
  wrap_env_ = reinterpret_cast<JNIEnv*>(&t_wrap_env);
  return reinterpret_cast<JavaVM*>(&g_wrap_vm);
#else
  (void)real_vm;
  (void)real_env;
  return nullptr;
#endif
}

void set_native_gl_hooks(const NativeGlHooks& hooks) {
  g_native_gl_hooks = hooks;
}

// ── AAssetManager provider bridge (libandroid AAsset* -> a4l's pkg)
// ─────────────────────────── libandroid's AAssetManager_open (bionic side)
// reads an app asset — Flutter's Dart kernel, snapshots, and flutter_assets —
// through a4l's pkg (glibc side), which owns the open APK and the zlib inflate
// its DEFLATE'd entries need. The callback inflates the whole asset into a
// glibc-owned buffer; libandroid serves getBuffer/getLength from it. libandroid
// invokes the callback on the CALLER's bionic %fs, so restore this thread's
// glibc %fs across the call (the same bionic->glibc hop ToGlibc does, but
// reachable from a raw C hook pointer and without aborting on a thread a4l
// never paired — a bionic-spawned engine thread — where running a4l's allocator
// would corrupt TLS).
namespace {
int (*g_asset_open_cb)(void*, const char*, void**, long*) = nullptr;
void (*g_asset_free_cb)(void*, void*) = nullptr;
void* g_asset_provider_user = nullptr;

int acl_asset_open_tramp(void* user,
                         const char* name,
                         void** out_buf,
                         long* out_len) {
  if (g_asset_open_cb == nullptr)
    return 0;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  // A bionic-spawned engine thread reading an asset needs a glibc %fs for pkg +
  // the allocator; pair it with an attach donor on demand (only fails if the
  // donor pool is exhausted). The read is %fs-agnostic memory work under the
  // donor -- no ART Thread / stack scanning involved.
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return 0;  // pool exhausted: miss rather than corrupt
  ndk_set_fs(glibc_fs);
  const int rc = g_asset_open_cb(user, name, out_buf, out_len);
  ndk_set_fs(bionic_fs);
  return rc;
}
void acl_asset_free_tramp(void* user, void* buf) {
  if (g_asset_free_cb == nullptr)
    return;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return;  // pool exhausted: leak rather than corrupt
  ndk_set_fs(glibc_fs);
  g_asset_free_cb(user, buf);
  ndk_set_fs(bionic_fs);
}

// AHardwareBuffer describe/acquire/release backing (Flutter external textures).
// The host ops are gfx::ahb_* (set by the runtime via set_ahb_ops, so
// libacl_ndk keeps no gfx link dep). describe (a struct read) and acquire (an
// atomic) are TLS-free, so their trampolines call the host op directly; release
// frees (glibc malloc), so it restores glibc %fs first, like
// acl_asset_free_tramp.
void (*g_ahb_describe_fn)(const void*, void*) = nullptr;
void (*g_ahb_acquire_fn)(void*) = nullptr;
void (*g_ahb_release_fn)(void*) = nullptr;
void acl_ahb_describe_tramp(const void* ahb, void* desc) {
  if (g_ahb_describe_fn != nullptr)
    g_ahb_describe_fn(ahb, desc);
}
void acl_ahb_acquire_tramp(void* ahb) {
  if (g_ahb_acquire_fn != nullptr)
    g_ahb_acquire_fn(ahb);
}
void acl_ahb_release_tramp(void* ahb) {
  if (g_ahb_release_fn == nullptr)
    return;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return;  // pool exhausted: leak rather than corrupt
  ndk_set_fs(glibc_fs);
  g_ahb_release_fn(ahb);
  ndk_set_fs(bionic_fs);
}

// ANativeWindow producer backing (libandroid's
// ANativeWindow_fromSurface/lock/unlockAndPost). All three touch host state
// (from_native_obj resolves a Surface's mNativeObject via host JNI + a reader
// registry; lock/unlock_post cycle a gfx BufferQueue + the allocator), so each
// restores glibc %fs like acl_asset_free_tramp. Self-guard on the runtime-set
// ops (set_anw_ops).
void* (*g_anw_from_fn)(void*) = nullptr;
int (*g_anw_lock_fn)(void*, AnwBuffer*) = nullptr;
int (*g_anw_unlock_fn)(void*) = nullptr;
void* acl_anw_from_tramp(void* surface) {
  if (g_anw_from_fn == nullptr)
    return nullptr;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return nullptr;
  ndk_set_fs(glibc_fs);
  void* r = g_anw_from_fn(surface);
  ndk_set_fs(bionic_fs);
  return r;
}
int acl_anw_lock_tramp(void* anw, void* out) {
  if (g_anw_lock_fn == nullptr)
    return -EINVAL;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return -EINVAL;
  ndk_set_fs(glibc_fs);
  const int r = g_anw_lock_fn(anw, static_cast<AnwBuffer*>(out));
  ndk_set_fs(bionic_fs);
  return r;
}
// The size of a window of the app's own, an image reader's for one. Its reader
// is looked up under a lock: glibc's reads the thread's ID through the thread
// pointer, and on arm64 with bionic's that is the page before the thread's TLS.
[[maybe_unused]] int acl_anw_one_size_tramp(void* window, int* w, int* h) {
  if (g_native_gl_hooks.one_window_size == nullptr)
    return 0;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return 0;
  ndk_set_fs(glibc_fs);
  const int known = g_native_gl_hooks.one_window_size(window, w, h);
  ndk_set_fs(bionic_fs);
  return known;
}
int (*g_anw_geometry_fn)(void*, int, int, int) = nullptr;
int acl_anw_geometry_tramp(void* anw, int w, int h, int format) {
  if (g_anw_geometry_fn == nullptr)
    return 0;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return -EINVAL;
  ndk_set_fs(glibc_fs);
  const int r = g_anw_geometry_fn(anw, w, h, format);
  ndk_set_fs(bionic_fs);
  return r;
}
int acl_anw_unlock_post_tramp(void* anw) {
  if (g_anw_unlock_fn == nullptr)
    return -EINVAL;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return -EINVAL;
  ndk_set_fs(glibc_fs);
  const int r = g_anw_unlock_fn(anw);
  ndk_set_fs(bionic_fs);
  return r;
}
}  // namespace

namespace {
// acl_config_display in libandroid.so once it is loaded, and what a4l has set
// (0: not set, the library keeps its default). Written from the thread that
// sets up or resizes the window and read by an app thread, one int at a time.
std::atomic<std::int32_t*> g_config_display_sym{nullptr};
std::atomic<std::int32_t> g_config_display[4];

void push_display_config() {
  std::int32_t* sym = g_config_display_sym.load(std::memory_order_acquire);
  if (sym == nullptr)
    return;
  for (int i = 0; i < 4; ++i) {
    const std::int32_t v = g_config_display[i].load(std::memory_order_relaxed);
    if (v > 0)
      __atomic_store_n(&sym[i], v, __ATOMIC_RELAXED);
  }
}
}  // namespace

void set_display_config(int width_px, int height_px, int density_dpi) {
  const int v[3] = {width_px, height_px, density_dpi};
  for (int i = 0; i < 3; ++i)
    if (v[i] > 0)
      g_config_display[i].store(v[i], std::memory_order_relaxed);
  push_display_config();
}

void set_color_scheme_config(int scheme) {
  if (scheme == 1 || scheme == 2)
    g_config_display[3].store(scheme, std::memory_order_relaxed);
  push_display_config();
}

void set_asset_provider(int (*open_cb)(void*, const char*, void**, long*),
                        void (*free_cb)(void*, void*),
                        void* user) {
  g_asset_open_cb = open_cb;
  g_asset_free_cb = free_cb;
  g_asset_provider_user = user;
}

// PCM output for libaaudio.so. The host side is an audio track: it allocates,
// locks and logs, so each call runs under the thread's glibc %fs. The callers
// are bionic-born threads (the shim's callback thread, Chromium's audio
// thread), which are paired with a donor on their first call.
const acl_audio_out_ops* g_audio_out = nullptr;
template <typename R, typename F>
R with_host_fs(R fail, F&& call) {
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return fail;  // pool exhausted: fail the call rather than corrupt
  ndk_set_fs(glibc_fs);
  R r = call();
  ndk_set_fs(bionic_fs);
  return r;
}
void* acl_audio_open_tramp(int rate, int channels) {
  if (g_audio_out == nullptr)
    return nullptr;
  return with_host_fs<void*>(nullptr,
                             [&] { return g_audio_out->open(rate, channels); });
}
int acl_audio_write_tramp(void* out, const std::int16_t* pcm, int frames) {
  return with_host_fs<int>(
      0, [&] { return g_audio_out->write(out, pcm, frames); });
}
void acl_audio_start_tramp(void* out) {
  with_host_fs<int>(0, [&] {
    g_audio_out->start(out);
    return 0;
  });
}
void acl_audio_stop_tramp(void* out) {
  with_host_fs<int>(0, [&] {
    g_audio_out->stop(out);
    return 0;
  });
}
int acl_audio_timestamp_tramp(void* out,
                              std::int64_t* frames,
                              std::int64_t* time_ns) {
  return with_host_fs<int>(
      0, [&] { return g_audio_out->timestamp(out, frames, time_ns); });
}
void acl_audio_close_tramp(void* out) {
  with_host_fs<int>(0, [&] {
    g_audio_out->close(out);
    return 0;
  });
}
const acl_audio_out_ops kAudioOutTramps = {
    &acl_audio_open_tramp, &acl_audio_write_tramp,     &acl_audio_start_tramp,
    &acl_audio_stop_tramp, &acl_audio_timestamp_tramp, &acl_audio_close_tramp,
};
void set_audio_out_ops(const acl_audio_out_ops* ops) {
  g_audio_out = ops;
}

// Image readers for libmediandk.so, the same way. The caller is an app's
// thread, or the shim's listener thread, which waits in wait().
const acl_image_reader_ops* g_image_reader = nullptr;
const acl_image_reader_ops kImageReaderTramps = {
    +[](std::int32_t w, std::int32_t h, std::uint64_t usage) -> void* {
      return with_host_fs<void*>(
          nullptr, [&] { return g_image_reader->create(w, h, usage); });
    },
    +[](void* reader) {
      with_host_fs<int>(0, [&] {
        g_image_reader->destroy(reader);
        return 0;
      });
    },
    +[](void* reader) -> void* {
      return with_host_fs<void*>(
          nullptr, [&] { return g_image_reader->surface(reader); });
    },
    +[](void* reader) -> void* {
      return with_host_fs<void*>(
          nullptr, [&] { return g_image_reader->acquire(reader); });
    },
    +[](void* reader, void* buffer) {
      with_host_fs<int>(0, [&] {
        g_image_reader->release(reader, buffer);
        return 0;
      });
    },
    +[](void* reader, int timeout_ms) -> int {
      return with_host_fs<int>(
          0, [&] { return g_image_reader->wait(reader, timeout_ms); });
    },
    +[](void* buffer, std::int32_t* w, std::int32_t* h) {
      // Both set where the host %fs cannot be had: a caller reads them.
      if (w != nullptr)
        *w = 0;
      if (h != nullptr)
        *h = 0;
      with_host_fs<int>(0, [&] {
        g_image_reader->picture(buffer, w, h);
        return 0;
      });
    },
};
void set_image_reader_ops(const acl_image_reader_ops* ops) {
  g_image_reader = ops;
}

// Pictures for libjnigraphics.so, the same way. The caller is any thread of
// the app's.
const acl_image_codec_ops* g_image_codec = nullptr;
constexpr int kImageInternalError = -8;  // ANDROID_IMAGE_DECODER_INTERNAL_ERROR
const acl_image_codec_ops kImageCodecTramps = {
    +[](const void* data,
        std::size_t size,
        void** codec,
        acl_image_header* header) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->create(data, size, codec, header);
      });
    },
    +[](void* codec) {
      with_host_fs<int>(0, [&] {
        g_image_codec->destroy(codec);
        return 0;
      });
    },
    +[](void* codec, std::int32_t format) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->set_format(codec, format);
      });
    },
    +[](void* codec, int required) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->set_unpremultiplied(codec, required);
      });
    },
    +[](void* codec, std::int32_t data_space) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->set_data_space(codec, data_space);
      });
    },
    +[](void* codec, std::int32_t w, std::int32_t h) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->set_target_size(codec, w, h);
      });
    },
    +[](void* codec,
        std::int32_t l,
        std::int32_t t,
        std::int32_t r,
        std::int32_t b) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->set_crop(codec, l, t, r, b);
      });
    },
    +[](void* codec, int sample, std::int32_t* w, std::int32_t* h) -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->sampled_size(codec, sample, w, h);
      });
    },
    +[](void* codec) -> std::size_t {
      return with_host_fs<std::size_t>(
          0, [&] { return g_image_codec->minimum_stride(codec); });
    },
    +[](void* codec, void* pixels, std::size_t stride, std::size_t size)
        -> int {
      return with_host_fs<int>(kImageInternalError, [&] {
        return g_image_codec->decode(codec, pixels, stride, size);
      });
    },
};
void set_image_codec_ops(const acl_image_codec_ops* ops) {
  g_image_codec = ops;
}

// PCM input for libOpenSLES.so, the same way. The caller is the shim's
// recording thread, or the app's thread that starts and stops a recorder.
const acl_audio_in_ops* g_audio_in = nullptr;
void* acl_audio_in_open_tramp(int rate, int channels) {
  if (g_audio_in == nullptr)
    return nullptr;
  return with_host_fs<void*>(nullptr,
                             [&] { return g_audio_in->open(rate, channels); });
}
void acl_audio_in_start_tramp(void* in) {
  with_host_fs<int>(0, [&] {
    g_audio_in->start(in);
    return 0;
  });
}
int acl_audio_in_read_tramp(void* in, std::int16_t* pcm, int frames) {
  return with_host_fs<int>(0,
                           [&] { return g_audio_in->read(in, pcm, frames); });
}
void acl_audio_in_stop_tramp(void* in) {
  with_host_fs<int>(0, [&] {
    g_audio_in->stop(in);
    return 0;
  });
}
void acl_audio_in_close_tramp(void* in) {
  with_host_fs<int>(0, [&] {
    g_audio_in->close(in);
    return 0;
  });
}
const acl_audio_in_ops kAudioInTramps = {
    &acl_audio_in_open_tramp,  &acl_audio_in_start_tramp,
    &acl_audio_in_read_tramp,  &acl_audio_in_stop_tramp,
    &acl_audio_in_close_tramp,
};
void set_audio_in_ops(const acl_audio_in_ops* ops) {
  g_audio_in = ops;
}

// A looper's first fd, from libandroid's ALooper_addFd on the looper's thread.
// The host side calls into Java, so it runs under the thread's glibc %fs.
void (*g_looper_used_fn)(int) = nullptr;
void acl_looper_used_tramp(int epoll_fd) {
  if (g_looper_used_fn == nullptr)
    return;
  const std::uintptr_t bionic_fs = ndk_get_fs();
  const std::uintptr_t glibc_fs = ensure_paired_glibc_fs();
  if (glibc_fs == 0)
    return;  // pool exhausted: the looper goes unwatched rather than corrupt
  ndk_set_fs(glibc_fs);
  g_looper_used_fn(epoll_fd);
  ndk_set_fs(bionic_fs);
}
void set_looper_used_hook(void (*used)(int)) {
  g_looper_used_fn = used;
}

void set_ahb_ops(void (*describe)(const void*, void*),
                 void (*acquire)(void*),
                 void (*release)(void*)) {
  g_ahb_describe_fn = describe;
  g_ahb_acquire_fn = acquire;
  g_ahb_release_fn = release;
}

void set_ahb_dmabuf_op(bool (*dmabuf)(const void*, AhbDmabuf*)) {
  g_ahb_dmabuf_fn = dmabuf;
}

void set_anw_ops(void* (*from_native_obj)(void*),
                 int (*lock)(void*, AnwBuffer*),
                 int (*unlock_post)(void*),
                 int (*geometry)(void*, int, int, int)) {
  g_anw_from_fn = from_native_obj;
  g_anw_lock_fn = lock;
  g_anw_unlock_fn = unlock_post;
  g_anw_geometry_fn = geometry;
}

// ── ALooper <-> Java Looper bridge
// ──────────────────────────────────────────────────────────── libandroid's
// acl_looper_bridge_{fd,pump} expose the current thread's NDK ALooper so a4l's
// main Java Looper can service it (see the libandroid side). These run the
// bionic exports as this thread — the main thread, which
// main_looper_bridge_fd attaches — under its bionic %fs.
namespace {
int (*g_bridge_fd_fn)() = nullptr;
void (*g_bridge_pump_fn)() = nullptr;
bool ensure_looper_bridge_syms() {
  static std::mutex mu;  // any thread with a Java Looper may be the first
  std::lock_guard<std::mutex> lk(mu);
  if (g_bridge_fd_fn != nullptr && g_bridge_pump_fn != nullptr)
    return true;
  BionicRuntime* rt = BionicRuntime::get();
  const char* sysroot = getenv("ACL_BIONIC_SYSROOT");
  if (rt == nullptr || sysroot == nullptr)
    return false;
  std::string err;
  void* la = rt->load((std::string(sysroot) + "/libandroid.so").c_str(), &err,
                      /*global=*/true);
  if (la == nullptr) {
    static bool told = false;
    if (!std::exchange(told, true))
      log::w(kTag, "looper bridge: {}", err);
    return false;
  }
  g_bridge_fd_fn =
      reinterpret_cast<int (*)()>(rt->symbol(la, "acl_looper_bridge_fd"));
  g_bridge_pump_fn =
      reinterpret_cast<void (*)()>(rt->symbol(la, "acl_looper_bridge_pump"));
  return g_bridge_fd_fn != nullptr && g_bridge_pump_fn != nullptr;
}
}  // namespace

int main_looper_bridge_fd() {
#if defined(__x86_64__) || defined(__aarch64__)
  // The caller is the main thread, and nothing has attached it when the app's
  // first native library was loaded on another thread (a WebView made off the
  // main thread before the first frame). load() and the bridge calls run
  // bionic code under RunScope, which aborts on a thread with no TCB.
  BionicRuntime* rt = BionicRuntime::get();
  if (rt == nullptr)
    return -1;
  if (std::string why; rt->attach_current_thread(&why) == 0) {
    log::w(kTag, "looper bridge: main thread not attached to bionic: {}", why);
    return -1;
  }
  if (!ensure_looper_bridge_syms())
    return -1;
  BionicRuntime::RunScope scope(*BionicRuntime::get());
  return g_bridge_fd_fn();
#else
  return -1;
#endif
}
void main_looper_bridge_pump() {
#if defined(__x86_64__) || defined(__aarch64__)
  // main_looper_bridge_fd resolves them first in a run with a window. In one
  // without (a browser's GPU process) the first pump is another thread's, and
  // left unresolved its Looper woke for ever for tasks nobody ran.
  if (BionicRuntime::get() == nullptr || !ensure_looper_bridge_syms())
    return;
  BionicRuntime::RunScope scope(*BionicRuntime::get());
  g_bridge_pump_fn();
#endif
}

BionicRuntime::LoadingFor::LoadingFor(jobject loader) {
#if defined(__x86_64__) || defined(__aarch64__)
  was_ = t_loading_class_loader;
  t_loading_class_loader = loader;
#else
  (void)loader;
#endif
}

BionicRuntime::LoadingFor::~LoadingFor() {
#if defined(__x86_64__) || defined(__aarch64__)
  t_loading_class_loader = was_;
#endif
}

jobject BionicRuntime::app_class_loader(JNIEnv* real_env) {
#if defined(__x86_64__) || defined(__aarch64__)
  if (real_env != nullptr && g_app_class_loader != nullptr)
    return real_env->NewLocalRef(g_app_class_loader);
#else
  (void)real_env;
#endif
  return nullptr;
}

void BionicRuntime::set_app_class_loader(JNIEnv* real_env, jobject loader) {
#if defined(__x86_64__) || defined(__aarch64__)
  if (real_env == nullptr)
    return;
  if (g_app_class_loader != nullptr) {
    real_env->DeleteGlobalRef(g_app_class_loader);
    g_app_class_loader = nullptr;
  }
  if (loader != nullptr)
    g_app_class_loader = real_env->NewGlobalRef(loader);
#else
  (void)real_env;
  (void)loader;
#endif
}

void* BionicRuntime::load_library(const char* abs_path,
                                  JavaVM* real_vm,
                                  JNIEnv* real_env,
                                  std::string* error) {
#if defined(__x86_64__) || defined(__aarch64__)
  // Wrap ART/libsigchain's signal handlers BEFORE running this lib's
  // constructors: a lib like libflutter.so spawns engine threads in its
  // .init_array, and a signal landing on one of those bionic-spawned threads (a
  // real fault, or ART's all-thread crash dump) must be serviced with a glibc
  // %fs — otherwise ART's handler crashes on it before the shim is even
  // installed. Idempotent.
  install_signal_shims();
  maybe_install_crashpad_shim_keeper(
      abs_path);  // re-assert a4l's fault shim over chromium's crashpad
  maybe_start_callprof_logger();   // ACL_NDK_CALLPROF: JNI down-call rate
                                   // profiler
  maybe_install_wv_fault_catch();  // ACL_WV_FAULT_CATCH: opt-in diagnostic to
                                   // see chromium's real crash
  // The calling thread need not be the main thread: an app can call
  // System.loadLibrary off a background Java thread (e.g. Sentry's
  // "SentryNdkLoadLi" loader thread doing SentryNdk.loadNativeLibraries).
  // Loading runs bionic code — dlopen, the lib's .init_array constructors,
  // JNI_OnLoad — so this thread needs its own bionic TCB before the RunScope
  // below swaps %fs to it. Attach now: idempotent for the already-bootstrapped
  // main thread, and for a bionic-born thread already paired through a prior
  // up-call it recovers that pairing. Without this, RunScope hits an unattached
  // thread and aborts the whole process.
  {
    std::string aerr;
    if (attach_current_thread(&aerr) == 0) {
      if (error)
        *error = "attach calling thread for native load failed: " + aerr;
      log::w(kTag, "load_library: cannot attach calling thread for {}: {}",
             abs_path, aerr);
      return nullptr;
    }
  }
  // Route the app's native logs (libflutter engine, Dart print, the debug
  // VM-service URL, any liblog user) into a4l's stream: bionic liblog's default
  // logd sink isn't running, so they otherwise vanish. Done via libandroid's
  // acl_ndk_log_init BEFORE loading `abs_path`, so its load-time constructor
  // logs are captured too. Once; best-effort. (A .init_array in libandroid
  // would not run under this loader, so a4l drives it explicitly.)
  {
    static std::atomic<bool> log_routed{false};
    if (!log_routed.exchange(true)) {
      if (const char* sysroot = getenv("ACL_BIONIC_SYSROOT")) {
        std::string lerr;
        // System properties for the app's native code, before any library
        // that would read them. The library is linked -z global, so loading
        // it is all there is to do (see acl_system_properties.c).
        if (load((std::string(sysroot) + "/libacl_sysprops.so").c_str(), &lerr,
                 /*global=*/true) == nullptr)
          log::w(kTag, "native system properties unavailable: {}", lerr);
        if (void* la = load((std::string(sysroot) + "/libandroid.so").c_str(),
                            &lerr, /*global=*/true)) {
          if (void* init = symbol(la, "acl_ndk_log_init")) {
            RunScope scope(*this);
            reinterpret_cast<void (*)()>(init)();
          }
          // Seed bionic's DNS resolver (no netd/dnsproxyd here, so getaddrinfo
          // would otherwise have no nameservers and every host lookup —
          // image/HTTP downloads — fails). Mirrors the host /etc/resolv.conf;
          // runs in bionic %fs since it calls libc resolver internals.
          if (void* seed = symbol(la, "acl_seed_dns_resolv")) {
            RunScope scope(*this);
            reinterpret_cast<void (*)()>(seed)();
          }
          // Point libandroid's AAssetManager at a4l's pkg-backed provider.
          // Installed unconditionally (this runs once, at first lib load,
          // possibly before set_asset_provider); the trampolines self-guard on
          // g_asset_open_cb and miss until a4l sets it. They restore glibc %fs
          // before entering a4l's asset reader — see set_asset_provider.
          if (void** o = static_cast<void**>(symbol(la, "acl_asset_open_hook")))
            *o = reinterpret_cast<void*>(&acl_asset_open_tramp);
          if (void** f = static_cast<void**>(symbol(la, "acl_asset_free_hook")))
            *f = reinterpret_cast<void*>(&acl_asset_free_tramp);
          if (void** u = static_cast<void**>(symbol(la, "acl_asset_user")))
            *u = g_asset_provider_user;
          // AConfiguration's display numbers: keep where they live and write
          // what a4l has set so far.
          if (auto* d = static_cast<std::int32_t*>(
                  symbol(la, "acl_config_display"))) {
            g_config_display_sym.store(d, std::memory_order_release);
            push_display_config();
          }
          // AHardwareBuffer describe/acquire/release hooks -> the %fs-aware
          // trampolines above (they self-guard on g_ahb_*_fn, which the runtime
          // sets to gfx::ahb_* via set_ahb_ops).
          if (void** d =
                  static_cast<void**>(symbol(la, "acl_ahb_describe_hook")))
            *d = reinterpret_cast<void*>(&acl_ahb_describe_tramp);
          if (void** a =
                  static_cast<void**>(symbol(la, "acl_ahb_acquire_hook")))
            *a = reinterpret_cast<void*>(&acl_ahb_acquire_tramp);
          if (void** r =
                  static_cast<void**>(symbol(la, "acl_ahb_release_hook")))
            *r = reinterpret_cast<void*>(&acl_ahb_release_tramp);
          // ANativeWindow producer hooks -> %fs-aware trampolines (self-guard
          // on g_anw_*_fn, set by the runtime via set_anw_ops to image_reader's
          // BufferQueue producer ops).
          // libaaudio.so's output. Left NULL where the runtime gave none, and
          // an AAudio stream then fails to open.
          if (g_audio_out != nullptr) {
            if (auto** ao = static_cast<const acl_audio_out_ops**>(
                    symbol(la, "acl_audio_out_ops")))
              *ao = &kAudioOutTramps;
          }
          // libmediandk.so's image readers: AImageReader_new then fails.
          if (g_image_reader != nullptr) {
            if (auto** ir = static_cast<const acl_image_reader_ops**>(
                    symbol(la, "acl_image_reader_ops")))
              *ir = &kImageReaderTramps;
          }
          // libjnigraphics.so's AImageDecoder.
          if (g_image_codec != nullptr) {
            if (auto** ic = static_cast<const acl_image_codec_ops**>(
                    symbol(la, "acl_image_codec_ops")))
              *ic = &kImageCodecTramps;
          }
          // libOpenSLES.so's input, on the same terms: a recorder then fails
          // to realize.
          if (g_audio_in != nullptr) {
            if (auto** ai = static_cast<const acl_audio_in_ops**>(
                    symbol(la, "acl_audio_in_ops")))
              *ai = &kAudioInTramps;
          }
          if (void** lu =
                  static_cast<void**>(symbol(la, "acl_looper_used_hook")))
            *lu = reinterpret_cast<void*>(&acl_looper_used_tramp);
          if (void** af = static_cast<void**>(symbol(la, "acl_anw_from_hook")))
            *af = reinterpret_cast<void*>(&acl_anw_from_tramp);
          if (void** al = static_cast<void**>(symbol(la, "acl_anw_lock_hook")))
            *al = reinterpret_cast<void*>(&acl_anw_lock_tramp);
          if (void** ap =
                  static_cast<void**>(symbol(la, "acl_anw_unlock_post_hook")))
            *ap = reinterpret_cast<void*>(&acl_anw_unlock_post_tramp);
          if (void** ag =
                  static_cast<void**>(symbol(la, "acl_anw_geometry_hook")))
            *ag = reinterpret_cast<void*>(&acl_anw_geometry_tramp);
        }
      }
    }
  }
  void* h = load(abs_path, error);
  if (!h) {
    // The load error otherwise only reaches the app as an UnsatisfiedLinkError
    // message, which apps with a custom native loader (Telegram's NativeLoader)
    // catch and hide — so log the real dlopen reason (missing dep, unresolved
    // symbol) here.
    log::w(kTag, "load_library failed: {} ({})", abs_path,
           error != nullptr && !error->empty() ? error->c_str() : "no dlerror");
    return nullptr;
  }
  // If this lib pulled in the bionic libEGL.so/libGLESv2.so forwarders (they
  // are its NEEDED deps, loaded by the line above), point them at host Mesa now
  // — before any GL call. Gated internally.
  install_gl_forwarders(
      this, opens_gl_on_demand(abs_path) || gl_linked_beside(abs_path));
  // Wrap unconditionally, not just for JNI_OnLoad: a lib whose natives are all
  // bound by NAME has no JNI_OnLoad, and its down-call trampolines still need
  // the wrapped env + the %fs pair that wrap_java_vm establishes (see
  // downcall_symbol).
  JavaVM* wvm = wrap_java_vm(real_vm, real_env);
  if (!wvm) {
    if (error)
      *error = "wrap_java_vm failed";
    return nullptr;
  }
  // libbinder_ndk.so, where the library needs it: its calls are Java's Binder
  // and Parcel, and AIBinder_new is given no JNIEnv to find them with. It keeps
  // the first VM it is given.
  if (void* init = symbol(h, "acl_binder_ndk_init")) {
    RunScope scope(*this);
    reinterpret_cast<void (*)(JavaVM*)>(init)(wvm);
  }
  void* onload = symbol(h, "JNI_OnLoad");
  if (onload) {
    jint ver;
    {
      RunScope scope(*this);
      ver = reinterpret_cast<jint (*)(JavaVM*, void*)>(onload)(wvm, nullptr);
    }
    if (ver == JNI_ERR || ver < JNI_VERSION_1_2) {
      // The app sees only an UnsatisfiedLinkError; name the library and what
      // its JNI_OnLoad returned here.
      log::w(kTag, "{}: JNI_OnLoad returned {:#x}, which rejects the VM",
             abs_path, static_cast<unsigned>(ver));
      if (error)
        *error = "JNI_OnLoad rejected the VM";
      return nullptr;
    }
    log::i(kTag, "{}: JNI_OnLoad ok (requested JNI {:#x})", abs_path, ver);
  }
  return h;
#else
  (void)abs_path;
  (void)real_vm;
  (void)real_env;
  if (error)
    *error = "bionic loader: arm64 TLS port pending";
  return nullptr;
#endif
}

void* BionicRuntime::downcall_symbol(void* handle,
                                     const char* sym,
                                     const char* sig,
                                     bool critical) {
#if defined(__x86_64__) || defined(__aarch64__)
  void* raw = symbol(handle, sym);
  if (raw == nullptr)
    return nullptr;  // not exported by name — the common, non-error case
  return make_downcall(
      raw,
      downcall_stack_slots(sig),  // size the stack-arg copy to the signature
      critical);
#else
  (void)handle;
  (void)sym;
  (void)sig;
  (void)critical;
  return nullptr;
#endif
}

bool BionicRuntime::was_registered(JNIEnv* env,
                                   jclass klass,
                                   const char* name,
                                   const char* sig) const {
#if defined(__x86_64__) || defined(__aarch64__)
  const std::lock_guard<std::mutex> lock(g_registered_mu);
  for (const Registered& r : g_registered)
    if (r.name == name && r.sig == sig && env->IsSameObject(r.cls, klass))
      return true;
  return false;
#else
  (void)env;
  (void)klass;
  (void)name;
  (void)sig;
  return false;
#endif
}
#endif  // ACL_HAVE_JNI

}  // namespace acl::ndk
