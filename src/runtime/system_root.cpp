// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
#include "runtime/system_root.h"

#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

namespace acl::runtime {
namespace {

std::string err(const std::string& what) {
  return what + ": " + std::strerror(errno);
}

bool write_file(const char* path, const std::string& text) {
  const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0)
    return false;
  const bool ok = ::write(fd, text.data(), text.size()) ==
                  static_cast<ssize_t>(text.size());
  ::close(fd);
  return ok;
}

// A namespace of mounts of this process's own: a mount namespace alone, for a
// process with CAP_SYS_ADMIN; or a user namespace that maps this user to
// itself, in which the process may mount. The second needs a process of one
// thread.
bool own_mount_namespace(bool user_namespace, std::string& why) {
  if (!user_namespace) {
    if (::unshare(CLONE_NEWNS) == 0)
      return true;
    why = err("unshare(CLONE_NEWNS)");
    return false;
  }
  const uid_t uid = ::geteuid();
  const gid_t gid = ::getegid();
  if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
    why = err("unshare(CLONE_NEWUSER | CLONE_NEWNS)");
    return false;
  }
  // The same ids inside as out, so files and devices are this user's as
  // before. The group map needs setgroups denied first.
  if (!write_file("/proc/self/setgroups", "deny") ||
      !write_file("/proc/self/uid_map",
                  std::to_string(uid) + " " + std::to_string(uid) + " 1\n") ||
      !write_file("/proc/self/gid_map",
                  std::to_string(gid) + " " + std::to_string(gid) + " 1\n")) {
    why = err("mapping this user into the user namespace");
    return false;
  }
  return true;
}

bool make_dir(const std::string& p) {
  return ::mkdir(p.c_str(), 0755) == 0 || errno == EEXIST;
}

bool bind(const std::string& from,
          const std::string& to,
          bool read_only,
          std::string& why) {
  if (::mount(from.c_str(), to.c_str(), nullptr, MS_BIND | MS_REC, nullptr) !=
      0) {
    why = err("bind " + from + " at " + to);
    return false;
  }
  if (read_only &&
      ::mount(nullptr, to.c_str(), nullptr,
              MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV,
              nullptr) != 0) {
    why = err("make " + to + " read-only");
    return false;
  }
  return true;
}

// The top-level entries of the machine's root, now at `old`, into `root`:
// directories bound as they are, links made again.
bool populate(const std::string& root,
              const std::string& old,
              const std::string& tz_src,
              std::string& why) {
  DIR* d = ::opendir(old.c_str());
  if (d == nullptr) {
    why = err("open " + old);
    return false;
  }
  bool ok = true;
  bool have_apex = false;
  std::vector<std::string> names;
  while (const dirent* e = ::readdir(d)) {
    const std::string n = e->d_name;
    if (n != "." && n != "..")
      names.push_back(n);
  }
  ::closedir(d);
  for (const std::string& n : names) {
    if (n == "system" || n == "fonts")
      continue;  // the runtime's, below
    if (n == "apex")
      have_apex = true;
    const std::string from = old + "/" + n;
    const std::string to = root + "/" + n;
    struct stat st{};
    if (::lstat(from.c_str(), &st) != 0)
      continue;
    if (S_ISLNK(st.st_mode)) {
      char target[4096];
      const ssize_t len = ::readlink(from.c_str(), target, sizeof(target) - 1);
      if (len <= 0)
        continue;
      target[len] = '\0';
      if (::symlink(target, to.c_str()) != 0) {
        why = err("link " + to);
        ok = false;
        break;
      }
      continue;
    }
    if (!S_ISDIR(st.st_mode))
      continue;
    if (!make_dir(to)) {
      why = err("make " + to);
      ok = false;
      break;
    }
    if (!bind(from, to, false, why)) {
      ok = false;
      break;
    }
  }
  if (ok && !have_apex && !tz_src.empty()) {
    // Bionic in the device build takes time zones only from this path.
    ok =
        make_dir(root + "/apex") && make_dir(root + "/apex/com.android.tzdata");
    if (!ok)
      why = err("make " + root + "/apex/com.android.tzdata");
    else
      ok = bind(tz_src, root + "/apex/com.android.tzdata", true, why);
  }
  return ok;
}

// Into `dir`, or to / if not. On the paths where nothing else can be done
// about a failure, which / always is.
void chdir_or_root(const char* dir) {
  if (::chdir(dir) != 0 && ::chdir("/") != 0) {
    // Nothing is left to go to.
  }
}

bool pivot_here() {
  return ::syscall(SYS_pivot_root, ".", ".") == 0 &&
         ::umount2(".", MNT_DETACH) == 0;
}

}  // namespace

bool bind_system_root(const std::string& system_dir,
                      const std::string& tzdata_dir,
                      const std::string& app_data_root,
                      bool user_namespace,
                      std::string& why) {
  struct stat st{};
  if (system_dir.empty() || system_dir.front() != '/' ||
      ::stat((system_dir + "/etc/fonts.xml").c_str(), &st) != 0 ||
      ::stat((system_dir + "/fonts").c_str(), &st) != 0) {
    why = system_dir + " has no etc/fonts.xml and fonts/";
    return false;
  }
  char cwd_buf[4096];
  const char* cwd = ::getcwd(cwd_buf, sizeof(cwd_buf));
  if (!own_mount_namespace(user_namespace, why))
    return false;
  // From here this process has its own copy of the machine's mounts; what is
  // done to it is seen nowhere else. Nothing done here travels back out.
  if (::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0) {
    why = err("make / private");
    return false;
  }
  // As bubblewrap does: a tmpfs over /tmp (which every machine has, and which
  // this covers here only) becomes the root, with the machine's root under it
  // at /oldroot. Everything is bound from there, /tmp included, which a tmpfs
  // over it would otherwise hide; then the new root is let go of the old.
  if (::mount("a4l-root", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") !=
      0) {
    why = err("mount a tmpfs for the new root");
    return false;
  }
  if (::chdir("/tmp") != 0 || !make_dir("newroot") || !make_dir("oldroot") ||
      ::syscall(SYS_pivot_root, ".", "oldroot") != 0) {
    why = err("pivot onto the tmpfs");
    chdir_or_root("/");
    ::umount2("/tmp", MNT_DETACH);
    return false;
  }
  if (::chdir("/") != 0) {
    why = err("chdir / on the tmpfs");
    chdir_or_root("/oldroot");
    pivot_here();
    chdir_or_root("/");
    return false;
  }
  const std::string root = "/newroot";
  const std::string old = "/oldroot";
  // pivot_root wants the new root to be a mount: bind it onto itself.
  bool ok =
      bind(root, root, false, why) &&
      populate(root, old, tzdata_dir.empty() ? "" : old + tzdata_dir, why);
  if (ok) {
    ok = make_dir(root + "/system") && make_dir(root + "/fonts");
    if (!ok)
      why = err("make /system and /fonts in the new root");
  }
  ok = ok && bind(old + system_dir, root + "/system", true, why) &&
       bind(old + system_dir + "/fonts", root + "/fonts", true, why);
  // The apps' data at Android's path. Only where the machine has no /data:
  // one that has is left as it is.
  if (ok && !app_data_root.empty() && app_data_root.front() == '/' &&
      ::stat((old + "/data").c_str(), &st) != 0 &&
      ::stat((old + app_data_root).c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    ok = make_dir(root + "/data") && make_dir(root + "/data/data");
    if (!ok)
      why = err("make /data/data in the new root");
    ok = ok && bind(old + app_data_root, root + "/data/data", false, why);
  }
  // Into it: the new root becomes / and the tmpfs, the machine's root under
  // it, is let go. On a failure, the machine's root again, as it was.
  if (ok && (::chdir(root.c_str()) != 0 || !pivot_here())) {
    why = err("pivot into the new root");
    ok = false;
  }
  if (!ok) {
    if (::chdir(old.c_str()) == 0)
      pivot_here();
    chdir_or_root("/");
    return false;
  }
  chdir_or_root(cwd != nullptr ? cwd : "/");
  return true;
}

}  // namespace acl::runtime
