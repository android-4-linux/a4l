// SPDX-License-Identifier: Apache-2.0
// Provenance: original test. The 010 and 015 layouts are read from androidx
// profileinstaller and AOSP art/libprofile (both Apache-2.0) as references.
// No GPL-3.0 sources.

#include <catch2/catch_test_macros.hpp>

#include <zlib.h>

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "pkg/art_profile.h"

using namespace acl::pkg;

namespace {

using Bytes = std::vector<std::uint8_t>;

void put16(Bytes& o, std::uint32_t v) {
  o.push_back(static_cast<std::uint8_t>(v));
  o.push_back(static_cast<std::uint8_t>(v >> 8));
}

void put32(Bytes& o, std::uint32_t v) {
  put16(o, v & 0xffff);
  put16(o, v >> 16);
}

std::uint32_t get(const Bytes& b, std::size_t at, int size) {
  std::uint32_t v = 0;
  for (int i = size - 1; i >= 0; --i)
    v = v << 8 | b.at(at + i);
  return v;
}

// One dex file's part of a 010 profile.
struct Dex010 {
  std::string name;
  std::uint32_t checksum = 0;
  std::uint32_t method_ids = 0;
  std::vector<std::uint32_t> hot;  // ascending
  std::vector<std::uint32_t> classes;
  std::set<std::uint32_t> startup, post;
  bool caches = false;  // give each hot method two inline caches
};

Bytes profile_010(const std::vector<Dex010>& dexes) {
  Bytes heads, data;
  for (const Dex010& d : dexes) {
    Bytes hot;
    std::uint32_t last = 0;
    for (std::uint32_t m : d.hot) {
      put16(hot, m - last);
      last = m;
      put16(hot, d.caches ? 2 : 0);
      if (d.caches) {
        put16(hot, 3);     // dex pc
        hot.push_back(1);  // one dex file's classes
        hot.push_back(0);  // its profile index
        hot.push_back(2);  // two classes
        put16(hot, 5);
        put16(hot, 9);
        put16(hot, 7);     // dex pc
        hot.push_back(7);  // megamorphic: no classes follow
      }
    }
    put16(heads, static_cast<std::uint32_t>(d.name.size()));
    put16(heads, static_cast<std::uint32_t>(d.classes.size()));
    put32(heads, static_cast<std::uint32_t>(hot.size()));
    put32(heads, d.checksum);
    put32(heads, d.method_ids);
    heads.insert(heads.end(), d.name.begin(), d.name.end());
    data.insert(data.end(), hot.begin(), hot.end());
    last = 0;
    for (std::uint32_t c : d.classes) {
      put16(data, c - last);
      last = c;
    }
    Bytes bits((2 * d.method_ids + 7) / 8);
    for (std::uint32_t m : d.startup)
      bits[m / 8] |= static_cast<std::uint8_t>(1 << (m % 8));
    for (std::uint32_t m : d.post) {
      const std::uint32_t b = m + d.method_ids;
      bits[b / 8] |= static_cast<std::uint8_t>(1 << (b % 8));
    }
    data.insert(data.end(), bits.begin(), bits.end());
  }
  Bytes body = heads;
  body.insert(body.end(), data.begin(), data.end());
  uLongf size = compressBound(static_cast<uLong>(body.size()));
  Bytes packed(size);
  REQUIRE(compress2(packed.data(), &size, body.data(),
                    static_cast<uLong>(body.size()), 6) == Z_OK);
  packed.resize(size);
  Bytes out = {'p', 'r', 'o', 0, '0', '1', '0', 0};
  out.push_back(static_cast<std::uint8_t>(dexes.size()));
  put32(out, static_cast<std::uint32_t>(body.size()));
  put32(out, static_cast<std::uint32_t>(packed.size()));
  out.insert(out.end(), packed.begin(), packed.end());
  return out;
}

// What a 015 profile says, read back.
struct Dex015 {
  std::string key;
  std::uint32_t checksum = 0, type_ids = 0, method_ids = 0;
  std::vector<std::uint32_t> classes;
  std::map<std::uint32_t, int> flags;  // method -> 1 hot | 2 startup | 4 post
};

std::vector<Dex015> read_015(const Bytes& p,
                             std::vector<std::uint32_t>& types) {
  REQUIRE(p.size() >= 12);
  REQUIRE(Bytes(p.begin(), p.begin() + 8) ==
          Bytes{'p', 'r', 'o', 0, '0', '1', '5', 0});
  const std::uint32_t n = get(p, 8, 4);
  std::vector<Dex015> dexes;
  std::map<std::uint32_t, Bytes> sections;
  for (std::uint32_t i = 0; i < n; ++i) {
    const std::size_t at = 12 + 16 * i;
    const std::uint32_t type = get(p, at, 4), off = get(p, at + 4, 4),
                        size = get(p, at + 8, 4), inflated = get(p, at + 12, 4);
    types.push_back(type);
    REQUIRE(off + size <= p.size());
    Bytes raw(p.begin() + off, p.begin() + off + size);
    if (inflated != 0) {
      Bytes out(inflated);
      uLongf got = inflated;
      REQUIRE(uncompress(out.data(), &got, raw.data(), size) == Z_OK);
      REQUIRE(got == inflated);
      raw = out;
    }
    sections[type] = raw;
  }
  const Bytes& d = sections.at(0);
  std::size_t at = 2;
  for (std::uint32_t i = 0, count = get(d, 0, 2); i < count; ++i) {
    Dex015 x;
    x.checksum = get(d, at, 4);
    x.type_ids = get(d, at + 4, 4);
    x.method_ids = get(d, at + 8, 4);
    const std::uint32_t len = get(d, at + 12, 2);
    x.key.assign(d.begin() + at + 14, d.begin() + at + 14 + len);
    at += 14 + len;
    dexes.push_back(x);
  }
  REQUIRE(at == d.size());
  if (sections.count(2)) {
    const Bytes& c = sections[2];
    for (at = 0; at < c.size();) {
      Dex015& x = dexes.at(get(c, at, 2));
      std::uint32_t type = 0;
      for (std::uint32_t i = 0, count = get(c, at + 2, 2); i < count; ++i) {
        type += get(c, at + 4 + 2 * i, 2);
        x.classes.push_back(type);
      }
      at += 4 + 2 * x.classes.size();
    }
  }
  if (sections.count(3)) {
    const Bytes& m = sections[3];
    for (at = 0; at < m.size();) {
      Dex015& x = dexes.at(get(m, at, 2));
      const std::size_t end = at + 6 + get(m, at + 2, 4);
      const int flags = static_cast<int>(get(m, at + 6, 2));
      std::vector<int> kept;
      for (int f : {2, 4})
        if (flags & f)
          kept.push_back(f);
      const std::size_t bits = at + 8;
      for (std::size_t k = 0; k < kept.size(); ++k)
        for (std::uint32_t i = 0; i < x.method_ids; ++i) {
          const std::size_t b = i + k * x.method_ids;
          if (m.at(bits + b / 8) >> (b % 8) & 1)
            x.flags[i] |= kept[k];
        }
      std::size_t h = bits + (kept.size() * x.method_ids + 7) / 8;
      std::uint32_t method = 0;
      for (; h < end; h += 4) {
        method += get(m, h, 2);
        REQUIRE(get(m, h + 2, 2) == 0);  // no inline caches
        x.flags[method] |= 1;
      }
      REQUIRE(h == end);
      at = end;
    }
  }
  return dexes;
}

// A lookup over a fixed set of dex files.
ProfileDexLookup dex_files(const std::map<std::string, ProfileDexFile>& files) {
  return [files](std::string_view name, ProfileDexFile& out) {
    const auto it = files.find(std::string(name));
    if (it == files.end())
      return false;
    out = it->second;
    return true;
  };
}

}  // namespace

TEST_CASE("a 010 baseline profile becomes the 015 profile ART reads", "[pkg]") {
  Dex010 a{"classes.dex", 0xAAAA0001, 50, {3, 7, 40}, {2, 9, 30}, {3, 41}, {7}};
  a.caches = true;
  Dex010 b{"classes2.dex", 0xBBBB0002, 20, {0}, {}, {}, {5}};
  const Bytes in = profile_010({a, b});
  std::string error;
  auto out = convert_baseline_profile(
      in,
      dex_files({{"classes.dex", {0xAAAA0001, 31, 50}},
                 {"classes2.dex", {0xBBBB0002, 12, 20}}}),
      "/opt/apps/Some App.apk", error);
  REQUIRE(out.has_value());
  CHECK(error.empty());
  CHECK(out->dex_files == 2);
  CHECK(out->skipped == 0);
  CHECK(out->classes == 3);
  CHECK(out->methods == 6);

  std::vector<std::uint32_t> types;
  const auto dexes = read_015(out->bytes, types);
  CHECK(types == std::vector<std::uint32_t>{0, 2, 3});
  REQUIRE(dexes.size() == 2);
  CHECK(dexes[0].key == "Some App.apk");
  CHECK(dexes[0].checksum == 0xAAAA0001);
  CHECK(dexes[0].type_ids == 31);
  CHECK(dexes[0].method_ids == 50);
  CHECK(dexes[0].classes == std::vector<std::uint32_t>{2, 9, 30});
  CHECK(dexes[0].flags ==
        std::map<std::uint32_t, int>{{3, 1 | 2}, {7, 1 | 4}, {40, 1}, {41, 2}});
  CHECK(dexes[1].key == "Some App.apk!classes2.dex");
  CHECK(dexes[1].classes.empty());
  CHECK(dexes[1].flags == std::map<std::uint32_t, int>{{0, 1}, {5, 4}});
}

TEST_CASE("profile entries for dex files the APK lacks are left out", "[pkg]") {
  Dex010 a{"base.apk!classes.dex", 1, 10, {1}, {}, {}, {}};
  Dex010 stale{"classes2.dex", 2, 10, {1}, {}, {}, {}};
  Dex010 absent{"classes3.dex", 3, 10, {1}, {}, {}, {}};
  Dex010 odd{"lib/x.dex", 4, 10, {1}, {}, {}, {}};
  std::string error;
  auto out = convert_baseline_profile(
      profile_010({a, stale, absent, odd}),
      dex_files({{"classes.dex", {1, 5, 10}},
                 {"classes2.dex", {0x22, 5, 10}},  // another build
                 {"lib/x.dex", {4, 5, 10}}}),
      "app.apk", error);
  REQUIRE(out.has_value());
  CHECK(out->dex_files == 1);
  CHECK(out->skipped == 3);
  std::vector<std::uint32_t> types;
  const auto dexes = read_015(out->bytes, types);
  REQUIRE(dexes.size() == 1);
  CHECK(dexes[0].key == "app.apk");
  // Only methods: no classes section.
  CHECK(types == std::vector<std::uint32_t>{0, 3});

  // A method count that differs is another build too; with nothing left,
  // there is no profile.
  out = convert_baseline_profile(profile_010({a}),
                                 dex_files({{"classes.dex", {1, 5, 11}}}),
                                 "app.apk", error);
  CHECK_FALSE(out.has_value());
  CHECK_FALSE(error.empty());
}

TEST_CASE("malformed baseline profiles are refused", "[pkg]") {
  const auto files = dex_files({{"classes.dex", {1, 8, 10}}});
  std::string error;
  auto refuses = [&](const Bytes& in) {
    error.clear();
    const bool refused =
        !convert_baseline_profile(in, files, "/a/app.apk", error).has_value();
    return refused && !error.empty();
  };
  const Bytes good = profile_010({{"classes.dex", 1, 10, {2}, {3}, {2}, {}}});
  REQUIRE_FALSE(refuses(good));

  CHECK(refuses({}));
  CHECK(refuses(Bytes(good.begin(), good.end() - 1)));  // cut short
  Bytes extra = good;
  extra.push_back(0);
  CHECK(refuses(extra));
  Bytes version = good;
  version[6] = '5';  // "015" as input
  CHECK(refuses(version));
  Bytes magic = good;
  magic[0] = 'x';
  CHECK(refuses(magic));
  // A method index past the dex file's methods.
  CHECK(refuses(profile_010({{"classes.dex", 1, 10, {10}, {}, {}, {}}})));
  // A class type id past its types.
  CHECK(refuses(profile_010({{"classes.dex", 1, 10, {2}, {8}, {}, {}}})));
  // More methods than a dex file holds.
  CHECK(refuses(profile_010({{"classes.dex", 1, 70000, {2}, {}, {}, {}}})));
  // Nothing in it.
  CHECK(refuses(profile_010({{"classes.dex", 1, 10, {}, {}, {}, {}}})));
  // A location with no file name.
  error.clear();
  CHECK_FALSE(convert_baseline_profile(good, files, "/a/", error).has_value());
  CHECK_FALSE(error.empty());
  // Or one ART would cut at the ':'.
  error.clear();
  CHECK_FALSE(
      convert_baseline_profile(good, files, "/a/x:y.apk", error).has_value());
  CHECK_FALSE(error.empty());
}

TEST_CASE("a profile larger than ART reads is refused", "[pkg]") {
  // Every method hot, startup and post-startup in six full dex files: about
  // 270 KB of method data each once inflated.
  std::vector<Dex010> dexes;
  std::map<std::string, ProfileDexFile> files;
  for (int i = 0; i < 6; ++i) {
    Dex010 d;
    d.name =
        i == 0 ? "classes.dex" : "classes" + std::to_string(i + 1) + ".dex";
    d.checksum = static_cast<std::uint32_t>(i + 1);
    d.method_ids = 65536;
    for (std::uint32_t m = 0; m < d.method_ids; ++m) {
      d.hot.push_back(m);
      d.startup.insert(m);
      d.post.insert(m);
    }
    files[d.name] = {d.checksum, 100, d.method_ids};
    dexes.push_back(d);
  }
  std::string error;
  auto out = convert_baseline_profile(profile_010(dexes), dex_files(files),
                                      "/a/app.apk", error);
  CHECK_FALSE(out.has_value());
  CHECK(error.find("1500000") != std::string::npos);

  dexes.resize(5);  // under the limit
  out = convert_baseline_profile(profile_010(dexes), dex_files(files),
                                 "/a/app.apk", error);
  REQUIRE(out.has_value());
  CHECK(out->methods == 5 * 65536);
}
