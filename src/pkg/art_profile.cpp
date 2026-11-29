// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. The two formats are read from Apache-2.0
// sources as references: profile 010 from androidx profileinstaller
// (ProfileTranscoder.java), profile 015 from AOSP
// art/libprofile/profile/profile_compilation_info.cc. No GPL-3.0 sources.
#include "pkg/art_profile.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <set>

namespace acl::pkg {
namespace {

constexpr std::uint8_t kMagic[4] = {'p', 'r', 'o', '\0'};
constexpr std::uint8_t kVersion010[4] = {'0', '1', '0', '\0'};
constexpr std::uint8_t kVersion015[4] = {'0', '1', '5', '\0'};

// Method flags; both formats number them the same way.
constexpr std::uint8_t kHot = 1;
constexpr std::uint8_t kStartup = 1 << 1;
constexpr std::uint8_t kPostStartup = 1 << 2;

// 010 inline cache entries that list no classes.
constexpr std::uint8_t kMissingTypes = 6;
constexpr std::uint8_t kMegamorphic = 7;

// 015 section types.
constexpr std::uint32_t kDexFilesSection = 0;
constexpr std::uint32_t kClassesSection = 2;
constexpr std::uint32_t kMethodsSection = 3;

// Dex instructions name types and methods with 16 bits.
constexpr std::uint32_t kMaxIds = 65536;
// No baseline profile comes near this; it bounds what a bad header can make
// this allocate.
constexpr std::uint32_t kMaxBody = 16u << 20;
constexpr std::size_t kMaxKey = 4096;
constexpr std::size_t kDexHeaderSize = 0x70;

class Reader {
 public:
  explicit Reader(std::span<const std::uint8_t> d) : d_(d) {}
  bool u8(std::uint8_t& v) {
    if (left() < 1)
      return false;
    v = d_[pos_++];
    return true;
  }
  bool u16(std::uint16_t& v) {
    if (left() < 2)
      return false;
    v = static_cast<std::uint16_t>(d_[pos_] | d_[pos_ + 1] << 8);
    pos_ += 2;
    return true;
  }
  bool u32(std::uint32_t& v) {
    if (left() < 4)
      return false;
    v = static_cast<std::uint32_t>(d_[pos_]) |
        static_cast<std::uint32_t>(d_[pos_ + 1]) << 8 |
        static_cast<std::uint32_t>(d_[pos_ + 2]) << 16 |
        static_cast<std::uint32_t>(d_[pos_ + 3]) << 24;
    pos_ += 4;
    return true;
  }
  bool take(std::size_t n, std::span<const std::uint8_t>& out) {
    if (left() < n)
      return false;
    out = d_.subspan(pos_, n);
    pos_ += n;
    return true;
  }
  bool skip(std::size_t n) {
    if (left() < n)
      return false;
    pos_ += n;
    return true;
  }
  std::size_t pos() const { return pos_; }
  std::size_t left() const { return d_.size() - pos_; }

 private:
  std::span<const std::uint8_t> d_;
  std::size_t pos_ = 0;
};

void put16(std::vector<std::uint8_t>& o, std::uint32_t v) {
  o.push_back(static_cast<std::uint8_t>(v));
  o.push_back(static_cast<std::uint8_t>(v >> 8));
}

void put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
  put16(o, v & 0xffff);
  put16(o, v >> 16);
}

std::uint32_t le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         static_cast<std::uint32_t>(p[1]) << 8 |
         static_cast<std::uint32_t>(p[2]) << 16 |
         static_cast<std::uint32_t>(p[3]) << 24;
}

// One dex file's part of the 010 profile.
struct Entry {
  std::string name;
  std::uint32_t checksum = 0;
  std::uint32_t method_ids = 0;
  std::uint16_t class_count = 0;
  std::uint32_t hot_size = 0;
  std::vector<std::uint16_t> classes;  // type ids, ascending, distinct
  std::vector<std::uint8_t> flags;     // per method id
};

bool fail(std::string& error, std::string msg) {
  error = std::move(msg);
  return false;
}

// classes.dex, classes2.dex, ...: the only dex files ART loads from an APK.
bool is_dex_name(std::string_view name) {
  constexpr std::string_view kPre = "classes", kSuf = ".dex";
  if (name.size() < kPre.size() + kSuf.size() || !name.starts_with(kPre) ||
      !name.ends_with(kSuf))
    return false;
  const std::string_view n =
      name.substr(kPre.size(), name.size() - kPre.size() - kSuf.size());
  if (n.empty())
    return true;
  if (n.size() > 5 || n[0] == '0' || n == "1")
    return false;
  return std::all_of(n.begin(), n.end(),
                     [](char c) { return c >= '0' && c <= '9'; });
}

// The hot methods, each followed by its inline caches, which are not kept: an
// app profile in 015 is complete without them.
bool read_hot(Reader& r, Entry& e, std::string& error) {
  if (e.hot_size > r.left())
    return fail(error, "the hot methods of " + e.name + " overrun the profile");
  const std::size_t end = r.pos() + e.hot_size;
  std::uint32_t method = 0;
  while (r.pos() < end) {
    std::uint16_t diff = 0, caches = 0;
    if (!r.u16(diff) || !r.u16(caches))
      return fail(error, "truncated hot method in " + e.name);
    method += diff;
    if (method >= e.method_ids)
      return fail(error, "method index " + std::to_string(method) +
                             " is out of range in " + e.name);
    e.flags[method] |= kHot;
    for (; caches > 0; --caches) {
      std::uint16_t pc = 0;
      std::uint8_t n = 0;
      if (!r.u16(pc) || !r.u8(n))
        return fail(error, "truncated inline cache in " + e.name);
      if (n == kMissingTypes || n == kMegamorphic)
        continue;
      for (; n > 0; --n) {
        std::uint8_t dex_index = 0, count = 0;
        if (!r.u8(dex_index) || !r.u8(count) || !r.skip(2u * count))
          return fail(error, "truncated inline cache in " + e.name);
      }
    }
    if (r.pos() > end)
      return fail(error,
                  "the hot methods of " + e.name + " are not the size given");
  }
  return true;
}

bool read_body(std::span<const std::uint8_t> body,
               std::size_t count,
               std::vector<Entry>& out,
               std::string& error) {
  Reader r(body);
  out.resize(count);
  for (Entry& e : out) {
    std::uint16_t name_size = 0;
    std::span<const std::uint8_t> name;
    if (!r.u16(name_size) || !r.u16(e.class_count) || !r.u32(e.hot_size) ||
        !r.u32(e.checksum) || !r.u32(e.method_ids) || !r.take(name_size, name))
      return fail(error, "truncated dex file header");
    e.name.assign(name.begin(), name.end());
    // A key from a tool other than the APK build may carry the APK's name
    // first: base.apk!classes2.dex.
    if (const std::size_t sep = e.name.find_first_of("!:");
        sep != std::string::npos)
      e.name.erase(0, sep + 1);
    if (e.method_ids > kMaxIds)
      return fail(error, e.name + " has " + std::to_string(e.method_ids) +
                             " methods, more than a dex file holds");
    e.flags.assign(e.method_ids, 0);
  }
  for (Entry& e : out) {
    if (!read_hot(r, e, error))
      return false;
    std::uint32_t type = 0;
    for (std::uint16_t i = 0; i < e.class_count; ++i) {
      std::uint16_t diff = 0;
      if (!r.u16(diff))
        return fail(error, "truncated classes of " + e.name);
      type += diff;
      if (type >= kMaxIds)
        return fail(error, "class type id out of range in " + e.name);
      if (i == 0 || diff != 0)
        e.classes.push_back(static_cast<std::uint16_t>(type));
    }
    // Two bits per method: the startup bitmap, then the post-startup one.
    std::span<const std::uint8_t> bits;
    if (!r.take((2u * e.method_ids + 7) / 8, bits))
      return fail(error, "truncated method flags of " + e.name);
    for (std::uint32_t m = 0; m < e.method_ids; ++m) {
      const std::uint32_t post = m + e.method_ids;
      if (bits[m >> 3] >> (m & 7) & 1)
        e.flags[m] |= kStartup;
      if (bits[post >> 3] >> (post & 7) & 1)
        e.flags[m] |= kPostStartup;
    }
  }
  if (r.left() != 0)
    return fail(error, "data after the last dex file");
  return true;
}

std::vector<std::uint8_t> deflate_all(const std::vector<std::uint8_t>& in) {
  uLongf size = compressBound(static_cast<uLong>(in.size()));
  std::vector<std::uint8_t> out(size);
  if (compress2(out.data(), &size, in.data(), static_cast<uLong>(in.size()),
                Z_DEFAULT_COMPRESSION) != Z_OK)
    return {};
  out.resize(size);
  return out;
}

}  // namespace

std::optional<ArtProfile> convert_baseline_profile(
    std::span<const std::uint8_t> baseline,
    const ProfileDexLookup& dex,
    std::string_view location,
    std::string& error) {
  error.clear();
  Reader r(baseline);
  std::span<const std::uint8_t> magic, version;
  std::uint8_t count = 0;
  std::uint32_t inflated = 0, compressed = 0;
  if (!r.take(4, magic) || std::memcmp(magic.data(), kMagic, 4) != 0) {
    error = "not a profile";
    return std::nullopt;
  }
  if (!r.take(4, version) || std::memcmp(version.data(), kVersion010, 4) != 0) {
    error = "profile version is not 010";
    return std::nullopt;
  }
  if (!r.u8(count) || !r.u32(inflated) || !r.u32(compressed)) {
    error = "truncated profile header";
    return std::nullopt;
  }
  if (compressed != r.left()) {
    error = "profile size does not match its header";
    return std::nullopt;
  }
  if (inflated > kMaxBody) {
    error = "profile body of " + std::to_string(inflated) + " bytes";
    return std::nullopt;
  }
  std::vector<std::uint8_t> body(inflated);
  uLongf got = inflated;
  if (inflated != 0 && (uncompress(body.data(), &got, baseline.data() + r.pos(),
                                   compressed) != Z_OK ||
                        got != inflated)) {
    error = "profile body does not inflate to its stated size";
    return std::nullopt;
  }
  std::vector<Entry> entries;
  if (!read_body(body, count, entries, error))
    return std::nullopt;

  const std::size_t slash = location.rfind('/');
  const std::string base(
      slash == std::string_view::npos ? location : location.substr(slash + 1));
  // ART keys a dex file by its file name, and takes what follows a ':' in a
  // key as a note about where the profile came from.
  if (base.empty() || base.size() + 20 > kMaxKey ||
      base.find_first_of(std::string_view(":\0", 2)) != std::string::npos) {
    error = "no usable file name in '" + std::string(location) + "'";
    return std::nullopt;
  }

  // Match each entry to a dex file in the APK.
  struct Match {
    const Entry* entry;
    ProfileDexFile dex;
  };
  std::vector<Match> matched;
  std::set<std::string> seen;
  ArtProfile out;
  for (const Entry& e : entries) {
    ProfileDexFile f;
    if (!is_dex_name(e.name) || !seen.insert(e.name).second ||
        !dex(e.name, f) || f.checksum != e.checksum ||
        f.method_ids != e.method_ids || f.type_ids > kMaxIds) {
      ++out.skipped;
      continue;
    }
    // The checksum says this is the dex file the profile was made for, so a
    // type id it does not have means the profile is corrupt, and ART would
    // refuse all of it.
    if (!e.classes.empty() && e.classes.back() >= f.type_ids) {
      error = "class type id " + std::to_string(e.classes.back()) +
              " is out of range in " + e.name;
      return std::nullopt;
    }
    matched.push_back({&e, f});
  }
  if (matched.empty()) {
    error = "the profile is for other dex files than the APK's";
    return std::nullopt;
  }

  std::vector<std::uint8_t> dex_section, class_section, method_section;
  put16(dex_section, static_cast<std::uint32_t>(matched.size()));
  for (std::size_t i = 0; i < matched.size(); ++i) {
    const Entry& e = *matched[i].entry;
    const ProfileDexFile& f = matched[i].dex;
    const std::string key =
        e.name == "classes.dex" ? base : base + "!" + e.name;
    put32(dex_section, f.checksum);
    put32(dex_section, f.type_ids);
    put32(dex_section, f.method_ids);
    put16(dex_section, static_cast<std::uint32_t>(key.size()));
    dex_section.insert(dex_section.end(), key.begin(), key.end());

    if (!e.classes.empty()) {
      put16(class_section, static_cast<std::uint32_t>(i));
      put16(class_section, static_cast<std::uint32_t>(e.classes.size()));
      std::uint32_t last = 0;
      for (std::uint16_t c : e.classes) {
        put16(class_section, c - last);
        last = c;
      }
      out.classes += e.classes.size();
    }

    std::uint8_t flags = 0;
    for (std::uint8_t f8 : e.flags)
      flags |= f8;
    if (flags == 0)
      continue;
    // One bitmap of method_ids bits per flag other than hot that some method
    // has, startup first; then the hot methods.
    std::vector<std::uint8_t> kept;
    for (std::uint8_t flag : {kStartup, kPostStartup})
      if (flags & flag)
        kept.push_back(flag);
    std::vector<std::uint8_t> data;
    put16(data, flags);
    const std::size_t at = data.size();
    data.resize(at + (kept.size() * e.method_ids + 7) / 8);
    std::vector<std::uint8_t> hot;
    std::uint32_t last = 0;
    for (std::uint32_t m = 0; m < e.method_ids; ++m) {
      const std::uint8_t mf = e.flags[m];
      if (mf == 0)
        continue;
      ++out.methods;
      for (std::size_t k = 0; k < kept.size(); ++k) {
        if (mf & kept[k]) {
          const std::size_t bit = m + k * e.method_ids;
          data[at + bit / 8] |= static_cast<std::uint8_t>(1u << (bit % 8));
        }
      }
      if (mf & kHot) {
        put16(hot, m - last);
        put16(hot, 0);  // no inline caches
        last = m;
      }
    }
    data.insert(data.end(), hot.begin(), hot.end());
    put16(method_section, static_cast<std::uint32_t>(i));
    put32(method_section, static_cast<std::uint32_t>(data.size()));
    method_section.insert(method_section.end(), data.begin(), data.end());
  }
  if (out.classes == 0 && out.methods == 0) {
    error = "the profile lists no classes or methods for the APK's dex files";
    return std::nullopt;
  }

  struct Section {
    std::uint32_t type;
    const std::vector<std::uint8_t>* raw;
    bool compress;
  };
  std::vector<Section> sections = {{kDexFilesSection, &dex_section, false}};
  // An empty section is left out: an inflated size of 0 would mark it stored.
  if (!class_section.empty())
    sections.push_back({kClassesSection, &class_section, true});
  if (!method_section.empty())
    sections.push_back({kMethodsSection, &method_section, true});

  std::size_t total = 12 + 16 * sections.size();
  for (const Section& s : sections)
    total += s.raw->size();
  if (total > kArtAppProfileLimit) {
    error = "the profile is " + std::to_string(total) +
            " bytes inflated; ART reads app profiles of up to " +
            std::to_string(kArtAppProfileLimit);
    return std::nullopt;
  }

  std::vector<std::vector<std::uint8_t>> stored;
  for (const Section& s : sections) {
    stored.push_back(s.compress ? deflate_all(*s.raw) : *s.raw);
    if (stored.back().empty()) {
      error = "deflate failed";
      return std::nullopt;
    }
  }
  std::vector<std::uint8_t>& o = out.bytes;
  o.insert(o.end(), kMagic, kMagic + 4);
  o.insert(o.end(), kVersion015, kVersion015 + 4);
  put32(o, static_cast<std::uint32_t>(sections.size()));
  std::uint32_t offset = static_cast<std::uint32_t>(12 + 16 * sections.size());
  for (std::size_t i = 0; i < sections.size(); ++i) {
    put32(o, sections[i].type);
    put32(o, offset);
    put32(o, static_cast<std::uint32_t>(stored[i].size()));
    put32(o, sections[i].compress
                 ? static_cast<std::uint32_t>(sections[i].raw->size())
                 : 0u);
    offset += static_cast<std::uint32_t>(stored[i].size());
  }
  for (const std::vector<std::uint8_t>& s : stored)
    o.insert(o.end(), s.begin(), s.end());
  out.dex_files = matched.size();
  return out;
}

std::optional<ArtProfile> art_profile_from_apk(const Apk& apk,
                                               std::string_view location,
                                               std::string& error) {
  error.clear();
  const Apk::Entry* entry = apk.find("assets/dexopt/baseline.prof");
  if (entry == nullptr)
    return std::nullopt;
  if (entry->uncomp_size > kMaxBody) {
    error =
        "baseline profile of " + std::to_string(entry->uncomp_size) + " bytes";
    return std::nullopt;
  }
  std::vector<std::uint8_t> baseline;
  ZipError zerr;
  if (!apk.read(*entry, baseline, zerr)) {
    error = "cannot read the baseline profile: " + zerr.message;
    return std::nullopt;
  }
  const ProfileDexLookup lookup = [&apk](std::string_view name,
                                         ProfileDexFile& out) {
    const Apk::Entry* d = apk.find(name);
    std::vector<std::uint8_t> head;
    ZipError ze;
    if (d == nullptr || !apk.read_head(*d, kDexHeaderSize, head, ze) ||
        head.size() < kDexHeaderSize ||
        std::memcmp(head.data(), "dex\n", 4) != 0)
      return false;
    out.checksum = d->crc32;
    out.type_ids = le32(head.data() + 0x40);
    out.method_ids = le32(head.data() + 0x58);
    return true;
  };
  std::optional<ArtProfile> p =
      convert_baseline_profile(baseline, lookup, location, error);
  if (!p && error.empty())
    error = "conversion failed";
  return p;
}

}  // namespace acl::pkg
