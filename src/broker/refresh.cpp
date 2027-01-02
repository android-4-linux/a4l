// SPDX-License-Identifier: Apache-2.0
// Provenance: see refresh.h. No GPL-3.0 sources.
#include "broker/refresh.h"

#include <fcntl.h>
#include <linux/netlink.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "acl_config.h"
#include "broker/installed.h"
#include "log/log.h"

extern char** environ;

namespace acl::broker {
namespace {

namespace fs = std::filesystem;
constexpr std::string_view kTag = "acl.refresh";
constexpr std::size_t kMaxPackages = 1024;

#if defined(__aarch64__)
constexpr const char* kIsa = "arm64";
#else
constexpr const char* kIsa = "x86_64";
#endif

std::string env(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr ? v : "";
}

// FNV-1a. Tells one build from another; it guards against nothing.
struct Hash {
  std::uint64_t h = 14695981039346656037ULL;
  void add(const char* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
      h = (h ^ static_cast<unsigned char>(p[i])) * 1099511628211ULL;
  }
  // The first `limit` bytes of the file.
  bool add_file(const fs::path& path, std::size_t limit) {
    std::ifstream in(path, std::ios::binary);
    std::array<char, 65536> buf;
    std::size_t got = 0;
    while (in && got < limit) {
      in.read(buf.data(),
              static_cast<std::streamsize>(std::min(buf.size(), limit - got)));
      const auto n = static_cast<std::size_t>(in.gcount());
      add(buf.data(), n);
      got += n;
    }
    return got > 0;
  }
};

std::string first_line(const fs::path& path) {
  std::ifstream in(path);
  std::string line;
  std::getline(in, line);
  return line;
}

std::string self_exe() {
  std::error_code ec;
  return fs::read_symlink("/proc/self/exe", ec).string();
}

// posix_spawn with no signal blocked: a4l blocks SIGTERM for its own threads
// (log/shutdown.h), and a compiler that inherited that would outlive a logout.
pid_t spawn(char* const* argv, char* const* envp) {
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_setsigmask(&attr, &none);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
  pid_t pid = -1;
  const int err = ::posix_spawn(&pid, argv[0], nullptr, &attr, argv, envp);
  posix_spawnattr_destroy(&attr);
  return err == 0 ? pid : -1;
}

// Runs `argv` and waits. The exit status; -1 when it did not start or a
// signal ended it.
int run_and_wait(std::vector<std::string> argv,
                 const std::vector<std::string>& set) {
  std::vector<std::string> env_s;
  for (char** e = environ; *e != nullptr; ++e) {
    const std::string_view kv(*e);
    const std::string_view name = kv.substr(0, kv.find('='));
    const bool replaced =
        std::any_of(set.begin(), set.end(), [&](const std::string& s) {
          return std::string_view(s).substr(0, s.find('=')) == name;
        });
    if (!replaced)
      env_s.emplace_back(kv);
  }
  env_s.insert(env_s.end(), set.begin(), set.end());
  std::vector<char*> a, e;
  for (std::string& s : argv)
    a.push_back(s.data());
  a.push_back(nullptr);
  for (std::string& s : env_s)
    e.push_back(s.data());
  e.push_back(nullptr);
  const pid_t pid = spawn(a.data(), e.data());
  if (pid < 0)
    return -1;
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR)
      return -1;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Nothing the user does is to wait for this: idle priority, and where the
// processors differ, the small ones.
void step_back() {
  sched_param none{};
  ::sched_setscheduler(0, SCHED_IDLE, &none);
  cpu_set_t may;
  if (::sched_getaffinity(0, sizeof may, &may) != 0)
    return;
  std::vector<std::pair<int, int>> cpus;  // capacity, number
  for (int i = 0; i < CPU_SETSIZE; ++i) {
    if (!CPU_ISSET(i, &may))
      continue;
    const std::string c = first_line("/sys/devices/system/cpu/cpu" +
                                     std::to_string(i) + "/cpu_capacity");
    if (c.empty())
      return;
    cpus.emplace_back(std::atoi(c.c_str()), i);
  }
  if (cpus.empty())
    return;
  const int least = std::min_element(cpus.begin(), cpus.end())->first;
  cpu_set_t small;
  CPU_ZERO(&small);
  for (const auto& [capacity, i] : cpus) {
    if (capacity == least)
      CPU_SET(i, &small);
  }
  ::sched_setaffinity(0, sizeof small, &small);
}

// The kernel's messages about devices, for the charger being plugged in.
int open_uevents() {
  const int fd = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
                          NETLINK_KOBJECT_UEVENT);
  if (fd < 0)
    return -1;
  sockaddr_nl addr{};
  addr.nl_family = AF_NETLINK;
  addr.nl_groups = 1;  // the kernel's own, not udev's
  if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

// Returns once the device does not run on its battery. False when it does and
// there is nothing to wait on.
bool wait_for_power(const std::string& dir) {
  if (!on_battery(dir))
    return true;
  const int fd = open_uevents();
  if (fd < 0) {
    log::i(kTag, "on battery, and no messages from the kernel: not now");
    return false;
  }
  log::i(kTag, "on battery: waiting for the charger");
  // Looked at again with the socket open: what changed before it is not told.
  bool power = !on_battery(dir);
  while (!power) {
    pollfd p{fd, POLLIN, 0};
    if (::poll(&p, 1, -1) < 0 && errno != EINTR)
      break;
    bool ours = false;
    std::array<char, 8192> buf;
    for (;;) {
      const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
      if (n <= 0) {
        // Messages were lost (ENOBUFS): one may have been ours.
        ours = ours || (n < 0 && errno == ENOBUFS);
        break;
      }
      const std::string_view m(buf.data(), static_cast<std::size_t>(n));
      ours = ours || m.find("SUBSYSTEM=power_supply") != std::string_view::npos;
    }
    power = ours && !on_battery(dir);
  }
  ::close(fd);
  return power;
}

// What a compiler that was stopped left: .<name>.<pid>.odex and the like.
void sweep(const fs::path& oat) {
  std::error_code ec;
  std::vector<fs::path> gone;
  for (const auto& f : fs::directory_iterator(oat, ec)) {
    const std::string name = f.path().filename().string();
    if (name.empty() || name[0] != '.')
      continue;
    const auto ext = name.rfind('.');
    const auto pid = name.rfind('.', ext - 1);
    if (ext == 0 || pid == std::string::npos || pid == 0)
      continue;
    const std::string digits = name.substr(pid + 1, ext - pid - 1);
    if (digits.empty() || digits.size() > 9 ||
        digits.find_first_not_of("0123456789") != std::string::npos)
      continue;
    if (::kill(std::stoi(digits), 0) != 0 && errno == ESRCH)
      gone.push_back(f.path());
  }
  for (const fs::path& p : gone)
    fs::remove(p, ec);
}

std::string data_home() {
  std::string d = env("XDG_DATA_HOME");
  if (d.empty() || d[0] != '/') {
    const std::string home = env("HOME");
    d = home.empty() ? "" : home + "/.local/share";
  }
  return d;
}

void repair_entries(const std::string& dir, const std::string& key) {
  const std::string broker = env("ACL_DESKTOP_BROKER");
  const fs::path done = fs::path(dir) / ".entries";
  // !ACL_HAVE_DESKTOP_ENTRY: -Ddesktop_entry=disabled, the packager's choice.
  if (!ACL_HAVE_DESKTOP_ENTRY || broker.empty() ||
      env("ACL_INSTALL_DESKTOP") == "0" || first_line(done) == key)
    return;
  const std::string data = data_home();
  if (data.empty())
    return;
  std::string apks, first;
  int count = 0;
  for (const std::string& p : installed_packages(dir, kMaxPackages)) {
    const std::string apk = installed_apk(dir, p);
    if (apk.empty() || !entry_needs_repair(data, p))
      continue;
    if (first.empty())
      first = apk;
    apks += (apks.empty() ? "" : "\n") + apk;
    ++count;
  }
  if (count > 0) {
    // DesktopInstall reads manifests and resources; no code of an app runs.
    const int rc = run_and_wait({self_exe(), "run", first, "--verify=off",
                                 "--main=org.acl.internal.DesktopInstall"},
                                {"ACL_DESKTOP_ACTION=repair",
                                 "ACL_DESKTOP_APKS=" + apks, "ACL_BROKER="});
    log::i(kTag, "launcher entries: {} looked at ({})", count, rc);
    if (rc != 0)
      return;  // again at the next start
  }
  // A desktop that looked for an icon before it was there keeps that there is
  // none until the theme's directory changes (icon theme specification).
  std::error_code ec;
  fs::last_write_time(fs::path(data) / "icons/hicolor",
                      fs::file_time_type::clock::now(), ec);
  std::ofstream(done, std::ios::trunc) << key << '\n';
}

void compile_apps(const std::string& dir, const std::string& key) {
  if (env("ACL_INSTALL_AOT") == "0")
    return;
  std::string power = env("ACL_TEST_POWER_SUPPLY");
  if (power.empty())
    power = "/sys/class/power_supply";
  int compiled = 0, left = 0;
  for (const std::string& p : installed_packages(dir, kMaxPackages)) {
    std::string apk = installed_apk(dir, p);
    const auto note_of = [](const std::string& base) {
      const fs::path b(base);
      return (b.parent_path() / "oat" / kIsa / (b.stem().string() + ".key"))
          .string();
    };
    if (apk.empty() || read_code_note(note_of(apk)).key == key)
      continue;
    if (!wait_for_power(power))
      return;
    // It may have been updated or uninstalled meanwhile.
    apk = installed_apk(dir, p);
    if (apk.empty())
      continue;
    const CodeNote note = read_code_note(note_of(apk));
    if (note.key == key)
      continue;
    sweep(fs::path(note_of(apk)).parent_path());
    std::vector<std::string> cmd = {self_exe(), "dexopt", apk};
    std::error_code ec;
    const fs::path dm = fs::path(apk).parent_path() / "base.dm";
    if (fs::is_regular_file(dm, ec))
      cmd.push_back("--dm=" + dm.string());
    if (note.filter == "speed")
      cmd.push_back("--filter=speed");
    const int rc = run_and_wait(cmd, {});
    log::i(kTag, "{}: {}", p,
           rc == 0 ? "compiled" : "not compiled (" + std::to_string(rc) + ")");
    ++(rc == 0 ? compiled : left);
  }
  if (compiled + left > 0)
    log::i(kTag, "compiled {} apps for this runtime, {} not", compiled, left);
}

}  // namespace

std::string runtime_key(const std::string& image,
                        const std::string& hostboot,
                        std::string_view isa) {
  Hash h;
  if (!h.add_file(hostboot, SIZE_MAX))
    return {};
  // The head of each file of the image: it has the checksums of the rest.
  std::error_code ec;
  std::vector<fs::path> arts;
  for (const auto& f :
       fs::directory_iterator(fs::path(image).parent_path() / isa, ec)) {
    if (f.path().extension() == ".art")
      arts.push_back(f.path());
  }
  std::sort(arts.begin(), arts.end());
  for (const fs::path& a : arts) {
    if (!h.add_file(a, 4096))
      return {};
  }
  if (arts.empty())
    return {};
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx",
                static_cast<unsigned long long>(h.h));
  return hex;
}

CodeNote read_code_note(const std::string& path) {
  std::ifstream in(path);
  CodeNote n;
  std::getline(in, n.key);
  std::getline(in, n.filter);
  return n;
}

bool write_code_note(const std::string& path, const CodeNote& note) {
  std::ofstream out(path, std::ios::trunc);
  out << note.key << '\n' << note.filter << '\n';
  out.close();
  return !out.fail();
}

bool on_battery(const std::string& dir) {
  std::error_code ec;
  for (const auto& d : fs::directory_iterator(dir, ec)) {
    // A mouse's battery is a battery too, with the scope "Device".
    if (first_line(d.path() / "type") == "Battery" &&
        first_line(d.path() / "scope") != "Device" &&
        first_line(d.path() / "status") == "Discharging")
      return true;
  }
  return false;
}

bool entry_needs_repair(const std::string& data, const std::string& package) {
  std::error_code ec;
  const fs::path entry =
      fs::path(data) / "applications" / (package + ".desktop");
  if (!fs::exists(entry, ec))
    return true;
  std::ifstream in(entry);
  bool ours = false, icon = false, program = false, categories = false;
  for (std::string line; std::getline(in, line);) {
    if (line == "X-A4L-Package=" + package)
      ours = true;
    else if (line == "Icon=" + package)
      icon = true;
    else if (line.rfind("Categories=", 0) == 0)
      categories = true;  // entries had none at first
    else if (line.rfind("Exec=", 0) == 0) {
      std::string p = line.substr(5);
      if (!p.empty() && p[0] == '"')
        p = p.substr(1, p.find('"', 1) - 1);
      else
        p = p.substr(0, p.find(' '));
      program = p.empty() || p[0] != '/' || ::access(p.c_str(), X_OK) == 0;
    }
  }
  if (!ours)
    return false;
  return !icon || !program || !categories ||
         !fs::is_regular_file(
             fs::path(data) / "icons/hicolor/256x256/apps" / (package + ".png"),
             ec);
}

int refresh(const std::string& packages_dir) {
  std::error_code ec;
  if (packages_dir.empty() || !fs::is_directory(packages_dir, ec))
    return 0;
  // One at a time; the lock is the kernel's to release.
  const std::string lock_path = packages_dir + "/.refresh.lock";
  const int lock = ::open(lock_path.c_str(),
                          O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) {
    if (lock >= 0)
      ::close(lock);
    log::i(kTag, "one runs already");
    return 0;
  }
  const std::string key = runtime_key(env("ACL_ART_BOOT_IMAGE"),
                                      env("ACL_ART_HOST_BOOTSTRAP"), kIsa);
  if (!key.empty()) {
    step_back();
    repair_entries(packages_dir, key);
    compile_apps(packages_dir, key);
  } else {
    log::i(kTag, "nothing to do: the runtime has no boot image");
  }
  ::close(lock);
  return 0;
}

int start_refresh(const std::string& packages_dir,
                  const std::string& socket_path) {
  std::error_code ec;
  if (env("ACL_REFRESH") == "0" || env("ACL_RUNTIME").empty() ||
      packages_dir.empty() || !fs::is_directory(packages_dir, ec))
    return -1;
  std::string self = self_exe(), cmd = "refresh",
              dir = "--packages=" + packages_dir;
  std::string broker = "ACL_DESKTOP_BROKER=" + socket_path;
  std::vector<char*> e;
  for (char** v = environ; *v != nullptr; ++v)
    e.push_back(*v);
  e.push_back(broker.data());
  e.push_back(nullptr);
  char* argv[] = {self.data(), cmd.data(), dir.data(), nullptr};
  return spawn(argv, e.data());
}

}  // namespace acl::broker
