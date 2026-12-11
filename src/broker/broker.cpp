// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155); unix(7), SCM_RIGHTS, SO_PEERCRED,
// poll(2). No GPL-3.0 sources.
#include "broker/broker.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "broker/uid_registry.h"
#include "log/log.h"

namespace acl::broker {
namespace {

constexpr const char* kTag = "acl.broker";
constexpr std::size_t kMaxApps = 256;
constexpr std::size_t kMaxNamesPerApp = 256;
constexpr std::size_t kMaxDatagram = 4096;

// ── Messages ───────────────────────────────────────────────────────────────

struct Writer {
  std::vector<std::uint8_t> b;
  Writer() { u32(kFrame); }
  Writer& u32(std::uint32_t v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    b.insert(b.end(), p, p + 4);
    return *this;
  }
  Writer& u64(std::uint64_t v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    b.insert(b.end(), p, p + 8);
    return *this;
  }
  Writer& str(std::string_view s) {
    u32(static_cast<std::uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
    return *this;
  }
};

struct Reader {
  const std::uint8_t* p;
  std::size_t n;
  bool ok = true;
  bool u32(std::uint32_t& v) { return take(&v, 4); }
  bool u64(std::uint64_t& v) { return take(&v, 8); }
  bool str(std::string& s, std::size_t max) {
    std::uint32_t len;
    if (!u32(len) || len > max || len > n)
      return ok = false;
    s.assign(reinterpret_cast<const char*>(p), len);
    p += len;
    n -= len;
    return true;
  }
  bool take(void* out, std::size_t k) {
    if (!ok || n < k)
      return ok = false;
    std::memcpy(out, p, k);
    p += k;
    n -= k;
    return true;
  }
};

// Sends without blocking: an app that does not read its connection is
// dropped, not waited for. `fd`, when >= 0, goes along as SCM_RIGHTS.
bool send_to(int sock, const Writer& w, int fd = -1) {
  iovec iov{const_cast<std::uint8_t*>(w.b.data()), w.b.size()};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  alignas(cmsghdr) std::uint8_t control[CMSG_SPACE(sizeof(int))];
  if (fd >= 0) {
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(c), &fd, sizeof fd);
  }
  for (;;) {
    if (::sendmsg(sock, &msg, MSG_NOSIGNAL | MSG_DONTWAIT) >= 0)
      return true;
    if (errno != EINTR)
      return false;
  }
}

// ── The broker ─────────────────────────────────────────────────────────────

struct App {
  int fd = -1;
  std::uint32_t id = 0;
  std::uint32_t pid = 0;
  std::uint32_t uid = 0;  // 0 until it registers
  std::string package;
  std::set<std::string> names;
};

class Broker {
 public:
  Broker(int listen_fd, UidRegistry& uids) : listen_(listen_fd), uids_(uids) {}

  void loop() {
    for (;;) {
      std::vector<pollfd> fds;
      fds.push_back({listen_, POLLIN, 0});
      std::vector<std::uint32_t> ids;
      for (const auto& [id, app] : apps_) {
        fds.push_back({app.fd, POLLIN, 0});
        ids.push_back(id);
      }
      if (::poll(fds.data(), fds.size(), -1) < 0) {
        if (errno == EINTR)
          continue;
        log::e(kTag, "poll: {}", std::strerror(errno));
        return;
      }
      if ((fds[0].revents & POLLIN) != 0)
        accept_one();
      for (std::size_t i = 1; i < fds.size(); ++i) {
        if (fds[i].revents != 0 && apps_.count(ids[i - 1]) != 0)
          read_one(ids[i - 1]);
      }
    }
  }

 private:
  void accept_one() {
    const int fd = ::accept4(listen_, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0)
      return;
    ucred cred{};
    socklen_t len = sizeof cred;
    if (apps_.size() >= kMaxApps ||
        ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 ||
        cred.uid != ::getuid()) {
      // Another user's process cannot reach the socket (its directory is
      // 0700); this is for a kernel that lets it anyway.
      ::close(fd);
      return;
    }
    App app;
    app.fd = fd;
    app.id = next_id_++;
    app.pid = static_cast<std::uint32_t>(cred.pid);
    apps_.emplace(app.id, std::move(app));
  }

  void read_one(std::uint32_t id) {
    App& app = apps_.at(id);
    std::uint8_t buf[kMaxDatagram];
    alignas(cmsghdr) std::uint8_t control[CMSG_SPACE(sizeof(int) * 8)];
    iovec iov{buf, sizeof buf};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    ssize_t got;
    do {
      got = ::recvmsg(app.fd, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    } while (got < 0 && errno == EINTR);
    if (got < 0 && errno == EAGAIN)
      return;
    // An app sends the broker no descriptors.
    bool sent_fds = false;
    for (cmsghdr* c = got > 0 ? CMSG_FIRSTHDR(&msg) : nullptr; c != nullptr;
         c = CMSG_NXTHDR(&msg, c)) {
      if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
        continue;
      const std::size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      for (std::size_t i = 0; i < k; ++i) {
        int fd;
        std::memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
        ::close(fd);
      }
      sent_fds = true;
    }
    if (got <= 0 || sent_fds ||
        (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 ||
        !handle(app, buf, static_cast<std::size_t>(got))) {
      drop(id);
    }
  }

  // False: the app broke the protocol, or its connection failed; drop it.
  bool handle(App& app, const std::uint8_t* p, std::size_t n) {
    Reader r{p, n};
    std::uint32_t frame, type;
    if (!r.u32(frame) || frame != kFrame || !r.u32(type))
      return false;
    if (app.uid == 0) {
      std::uint32_t version;
      std::string package;
      if (type != Register || !r.u32(version) || !r.str(package, kMaxName) ||
          r.n != 0)
        return false;
      if (version != kVersion || !valid_package(package)) {
        log::w(kTag, "pid {}: refused (version {}, package '{}')", app.pid,
               version, valid_package(package) ? package : "?");
        return false;
      }
      const std::uint32_t uid = uids_.uid_for(package);
      if (uid == 0) {
        log::w(kTag, "no uid left for {}", package);
        return false;
      }
      app.uid = uid;
      app.package = package;
      log::i(kTag, "app {}: {} pid {} uid {}", app.id, package, app.pid, uid);
      return send_to(app.fd, Writer().u32(Registered).u32(uid).u32(app.id));
    }
    if (type == Publish) {
      std::string name;
      if (!r.str(name, kMaxName) || r.n != 0 || name.empty())
        return false;
      if (name.rfind(kAppPrefix, 0) == 0) {
        log::w(kTag, "app {}: may not publish '{}'", app.id, name);
        return true;
      }
      if (app.names.size() >= kMaxNamesPerApp && app.names.count(name) == 0)
        return false;
      // As ServiceManager.addService: the last to add a name has it.
      if (auto it = names_.find(name);
          it != names_.end() && it->second != app.id)
        apps_.at(it->second).names.erase(name);
      names_[name] = app.id;
      app.names.insert(name);
      return true;
    }
    if (type == Lookup) {
      std::uint64_t request;
      std::string name;
      if (!r.u64(request) || !r.str(name, kMaxName) || r.n != 0)
        return false;
      return lookup(app, request, name);
    }
    return false;
  }

  bool lookup(App& app, std::uint64_t request, const std::string& name) {
    Writer w;
    w.u32(LookedUp).u64(request);
    const std::uint32_t owner_id = owner_of(name);
    if (owner_id == 0)
      return send_to(app.fd, w.u32(kNotFound).u32(0).u32(0).u32(0));
    if (owner_id == app.id)
      return send_to(app.fd,
                     w.u32(kSelf).u32(app.id).u32(app.uid).u32(app.pid));
    App& owner = apps_.at(owner_id);
    const auto pair = std::minmax(app.id, owner.id);
    if (pairs_.count(pair) != 0) {
      return send_to(
          app.fd,
          w.u32(kLinkExisting).u32(owner.id).u32(owner.uid).u32(owner.pid));
    }
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0)
      return send_to(app.fd, w.u32(kNotFound).u32(0).u32(0).u32(0));
    // The owner hears first, so a link it is told of exists before it is
    // asked to use it.
    const bool told = send_to(
        owner.fd, Writer().u32(Connect).u32(app.id).u32(app.uid).u32(app.pid),
        sv[0]);
    ::close(sv[0]);
    if (!told) {
      ::close(sv[1]);
      const std::uint32_t gone = owner.id;
      drop(gone);
      return send_to(app.fd, w.u32(kNotFound).u32(0).u32(0).u32(0));
    }
    pairs_.insert(pair);
    const bool ok = send_to(
        app.fd, w.u32(kLinkNew).u32(owner.id).u32(owner.uid).u32(owner.pid),
        sv[1]);
    ::close(sv[1]);
    return ok;
  }

  // The app a name leads to, or 0: the app that published it, or for
  // kAppPrefix + package, an app of that package (the one registered last).
  std::uint32_t owner_of(const std::string& name) const {
    if (name.rfind(kAppPrefix, 0) == 0) {
      const std::string_view package =
          std::string_view(name).substr(kAppPrefix.size());
      std::uint32_t found = 0;
      for (const auto& [id, a] : apps_) {
        if (a.uid != 0 && a.package == package)
          found = id;  // ids grow, so the last is the newest
      }
      return found;
    }
    const auto it = names_.find(name);
    return it == names_.end() ? 0 : it->second;
  }

  void drop(std::uint32_t id) {
    auto it = apps_.find(id);
    if (it == apps_.end())
      return;
    for (const std::string& name : it->second.names) {
      if (auto n = names_.find(name); n != names_.end() && n->second == id)
        names_.erase(n);
    }
    for (auto p = pairs_.begin(); p != pairs_.end();) {
      p = (p->first == id || p->second == id) ? pairs_.erase(p) : std::next(p);
    }
    if (it->second.uid != 0)
      log::i(kTag, "app {}: {} gone", id, it->second.package);
    ::close(it->second.fd);
    apps_.erase(it);
  }

  int listen_;
  UidRegistry& uids_;
  std::uint32_t next_id_ = 1;
  std::map<std::uint32_t, App> apps_;
  std::map<std::string, std::uint32_t> names_;
  std::set<std::pair<std::uint32_t, std::uint32_t>> pairs_;
};

bool match(std::string_view arg, std::string_view key, std::string& value) {
  if (arg.substr(0, key.size()) != key)
    return false;
  value = std::string(arg.substr(key.size()));
  return true;
}

// The socket's directory: made 0700 if missing, else it must be a directory
// of this user's that no one else can enter.
bool own_directory(const std::string& dir) {
  if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
    log::e(kTag, "{}: {}", dir, std::strerror(errno));
    return false;
  }
  struct stat st{};
  if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      st.st_uid != ::getuid() || (st.st_mode & 077) != 0) {
    log::e(kTag, "{}: not a private directory of this user's", dir);
    return false;
  }
  return true;
}

int connect_to(const std::string& path) {
  sockaddr_un addr{};
  if (path.size() >= sizeof addr.sun_path)
    return -1;
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return -1;
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) !=
      0) {
    const int err = errno;
    ::close(fd);
    errno = err;
    return -1;
  }
  return fd;
}

}  // namespace

bool valid_package(std::string_view name) {
  if (name.empty() || name.size() > kMaxName)
    return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_';
  });
}

std::string default_socket_path() {
  const char* run = std::getenv("XDG_RUNTIME_DIR");
  if (run == nullptr || *run == '\0')
    return {};
  return std::string(run) + "/a4l/broker.sock";
}

std::string default_uids_path() {
  if (const char* data = std::getenv("XDG_DATA_HOME");
      data != nullptr && *data == '/')
    return std::string(data) + "/a4l/uids";
  if (const char* home = std::getenv("HOME"); home != nullptr && *home == '/')
    return std::string(home) + "/.local/share/a4l/uids";
  return {};
}

int run(int argc, const char* const* argv) {
  std::string socket_path = default_socket_path();
  std::string uids_path = default_uids_path();
  for (int i = 0; i < argc; ++i) {
    std::string v;
    if (match(argv[i], "--socket=", v)) {
      socket_path = v;
    } else if (match(argv[i], "--uids=", v)) {
      uids_path = v;
    } else {
      log::e(kTag, "usage: a4l broker [--socket=PATH] [--uids=PATH]");
      return 2;
    }
  }
  if (socket_path.empty() || uids_path.empty()) {
    log::e(kTag, "no socket or uid file path (XDG_RUNTIME_DIR, HOME)");
    return 2;
  }
  const std::string dir = socket_path.substr(0, socket_path.rfind('/'));
  if (dir.empty() || !own_directory(dir))
    return 1;

  UidRegistry uids(uids_path);
  if (!uids.load())
    return 1;

  // A socket left by a broker that ended is removed; one a broker answers on
  // is not taken over.
  if (const int fd = connect_to(socket_path); fd >= 0) {
    ::close(fd);
    log::e(kTag, "a broker already runs on {}", socket_path);
    return 1;
  }
  ::unlink(socket_path.c_str());
  sockaddr_un addr{};
  if (socket_path.size() >= sizeof addr.sun_path) {
    log::e(kTag, "{}: path too long", socket_path);
    return 1;
  }
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);
  // Non-blocking, so an app that goes between poll and accept costs nothing.
  const int listen_fd =
      ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (listen_fd < 0 ||
      ::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr),
             sizeof addr) != 0 ||
      ::chmod(socket_path.c_str(), 0600) != 0 || ::listen(listen_fd, 16) != 0) {
    log::e(kTag, "{}: {}", socket_path, std::strerror(errno));
    return 1;
  }
  log::i(kTag, "listening on {} (uids in {})", socket_path, uids_path);
  Broker(listen_fd, uids).loop();
  return 1;
}

bool register_app(const std::string& package) {
  const char* want = std::getenv("ACL_BROKER");
  if (want == nullptr || *want == '\0')
    return false;
  const std::string path =
      std::string_view(want) == "1" ? default_socket_path() : want;
  if (!valid_package(package)) {
    log::w(kTag, "package '{}' cannot register", package);
    return false;
  }
  const int fd = connect_to(path);
  if (fd < 0) {
    log::w(kTag, "no broker on {}: {}", path, std::strerror(errno));
    return false;
  }
  // The broker answers at once; a broker that does not is not waited on.
  timeval tv{5, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  Writer w;
  w.u32(Register).u32(kVersion).str(package);
  std::uint8_t buf[64];
  ssize_t got = -1;
  if (::send(fd, w.b.data(), w.b.size(), MSG_NOSIGNAL) ==
      static_cast<ssize_t>(w.b.size())) {
    do {
      got = ::recv(fd, buf, sizeof buf, 0);
    } while (got < 0 && errno == EINTR);
  }
  Reader r{buf, got > 0 ? static_cast<std::size_t>(got) : 0};
  std::uint32_t frame = 0, type = 0, uid = 0, id = 0;
  if (got <= 0 || !r.u32(frame) || !r.u32(type) || !r.u32(uid) || !r.u32(id) ||
      frame != kFrame || type != Registered || uid < kFirstUid ||
      uid > kLastUid) {
    log::w(kTag, "the broker on {} did not register {}", path, package);
    ::close(fd);
    return false;
  }
  timeval none{0, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);
  ::setenv("ACL_APP_UID", std::to_string(uid).c_str(), 1);
  ::setenv("ACL_BROKER_FD", std::to_string(fd).c_str(), 1);
  log::i(kTag, "registered {} with the broker: uid {}, app {}", package, uid,
         id);
  return true;
}

}  // namespace acl::broker
