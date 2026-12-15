// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; android/system_fonts.h, font.h and font_matcher.h
// as the Android NDK reference documents them, and the form of fonts.xml. No
// GPL-3.0 sources.
//
// The NDK's system font API, in libandroid.so: the fonts /system/etc/fonts.xml
// names, which is where Java code and an app's own Skia look as well. A match
// goes by family, style and weight. It does not look at which characters a font
// has: the run is always the whole text.
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ACL_EXPORT __attribute__((visibility("default")))

#define FONTS_XML "/system/etc/fonts.xml"
#define FONTS_DIR "/system/fonts/"
#define MAX_XML (1 << 20)
#define MAX_FONTS 1024
#define MAX_ALIASES 256
#define MAX_AXES 8

typedef struct AFont {
  char path[256];
  char family[64];  // empty for a fallback family, which has no name
  char locale[64];  // empty for none
  uint16_t weight;
  bool italic;
  size_t index;
  size_t axes;
  uint32_t axis_tag[MAX_AXES];
  float axis_value[MAX_AXES];
} AFont;

typedef struct Alias {
  char name[64];
  char to[64];
  int weight;  // 0 for the weight asked for
} Alias;

typedef struct ASystemFontIterator {
  size_t next;
} ASystemFontIterator;

typedef struct AFontMatcher {
  uint16_t weight;
  bool italic;
} AFontMatcher;

static AFont* g_fonts;  // read once, never changed after
static size_t g_font_count;
static Alias* g_aliases;
static size_t g_alias_count;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

// The value of attribute `name` in the tag text [p, end), into `out`; false,
// and `out` empty, where it has none or one that does not fit.
static bool attr(const char* p,
                 const char* end,
                 const char* name,
                 char* out,
                 size_t cap) {
  const size_t n = strlen(name);
  out[0] = '\0';
  for (; p + n + 2 < end; p++) {
    if ((p[0] != ' ' && p[0] != '\n' && p[0] != '\t' && p[0] != '\r') ||
        strncmp(p + 1, name, n) != 0 || p[1 + n] != '=')
      continue;
    const char* v = p + n + 2;
    if (v >= end || (*v != '"' && *v != '\''))
      return false;
    const char* close = memchr(v + 1, *v, (size_t)(end - v - 1));
    if (close == NULL || (size_t)(close - v - 1) >= cap)
      return false;
    memcpy(out, v + 1, (size_t)(close - v - 1));
    out[close - v - 1] = '\0';
    return true;
  }
  return false;
}

static bool is_tag(const char* p, const char* end, const char* name) {
  const size_t n = strlen(name);
  return (size_t)(end - p) >= n && strncmp(p, name, n) == 0 &&
         (p + n == end || strchr(" \n\t\r/", p[n]) != NULL);
}

// The file name is the element's text up to its first child.
static bool set_path(AFont* f, const char* text, const char* end) {
  while (text < end && strchr(" \n\t\r", *text) != NULL)
    text++;
  while (end > text && strchr(" \n\t\r", end[-1]) != NULL)
    end--;
  if (text == end || memchr(text, '/', (size_t)(end - text)) != NULL)
    return false;
  const int n = snprintf(f->path, sizeof(f->path), FONTS_DIR "%.*s",
                         (int)(end - text), text);
  return n > 0 && (size_t)n < sizeof(f->path);
}

static void parse(const char* p, const char* end) {
  char family[64] = "";
  char locale[64] = "";
  char v[64];
  AFont* font = NULL;  // the <font> that is open
  while ((p = memchr(p, '<', (size_t)(end - p))) != NULL) {
    p++;
    if (end - p >= 3 && strncmp(p, "!--", 3) == 0) {
      p = strstr(p + 3, "-->");
      if (p == NULL)
        return;
      continue;
    }
    const char* close = memchr(p, '>', (size_t)(end - p));
    if (close == NULL)
      return;
    if (is_tag(p, close, "family")) {
      attr(p, close, "name", family, sizeof(family));
      attr(p, close, "lang", locale, sizeof(locale));
    } else if (is_tag(p, close, "font") && g_font_count < MAX_FONTS) {
      font = &g_fonts[g_font_count];
      memset(font, 0, sizeof(*font));
      memcpy(font->family, family, sizeof(family));
      memcpy(font->locale, locale, sizeof(locale));
      const int weight = attr(p, close, "weight", v, sizeof(v)) ? atoi(v) : 400;
      font->weight = (uint16_t)(weight < 1 || weight > 1000 ? 400 : weight);
      font->italic =
          attr(p, close, "style", v, sizeof(v)) && strcmp(v, "italic") == 0;
      font->index =
          attr(p, close, "index", v, sizeof(v)) ? strtoul(v, NULL, 10) : 0;
      const char* stop = memchr(close, '<', (size_t)(end - close));
      if (stop != NULL && set_path(font, close + 1, stop))
        g_font_count++;
      else
        font = NULL;
    } else if (is_tag(p, close, "/font")) {
      font = NULL;
    } else if (is_tag(p, close, "axis") && font != NULL &&
               font->axes < MAX_AXES) {
      if (attr(p, close, "tag", v, sizeof(v)) && strlen(v) == 4) {
        const uint32_t tag = (uint32_t)(uint8_t)v[0] << 24 |
                             (uint32_t)(uint8_t)v[1] << 16 |
                             (uint32_t)(uint8_t)v[2] << 8 | (uint8_t)v[3];
        if (attr(p, close, "stylevalue", v, sizeof(v))) {
          font->axis_tag[font->axes] = tag;
          font->axis_value[font->axes++] = strtof(v, NULL);
        }
      }
    } else if (is_tag(p, close, "alias") && g_alias_count < MAX_ALIASES) {
      Alias* a = &g_aliases[g_alias_count];
      if (attr(p, close, "name", a->name, sizeof(a->name)) &&
          attr(p, close, "to", a->to, sizeof(a->to))) {
        a->weight = attr(p, close, "weight", v, sizeof(v)) ? atoi(v) : 0;
        g_alias_count++;
      }
    }
    p = close;
  }
}

static void load(void) {
  g_fonts = calloc(MAX_FONTS, sizeof(*g_fonts));
  g_aliases = calloc(MAX_ALIASES, sizeof(*g_aliases));
  char* xml = malloc(MAX_XML + 1);
  FILE* f = fopen(FONTS_XML, "re");
  if (g_fonts != NULL && g_aliases != NULL && xml != NULL && f != NULL) {
    const size_t n = fread(xml, 1, MAX_XML, f);
    xml[n] = '\0';
    parse(xml, xml + n);
  }
  if (f != NULL)
    fclose(f);
  free(xml);
}

static AFont* copy_of(const AFont* f) {
  AFont* out = malloc(sizeof(*out));
  if (out != NULL)
    *out = *f;
  return out;
}

ACL_EXPORT ASystemFontIterator* ASystemFontIterator_open(void) {
  pthread_once(&g_once, load);
  return calloc(1, sizeof(ASystemFontIterator));
}
ACL_EXPORT void ASystemFontIterator_close(ASystemFontIterator* it) {
  free(it);
}
// Each font once, though more than one family can name it.
ACL_EXPORT AFont* ASystemFontIterator_next(ASystemFontIterator* it) {
  while (it != NULL && it->next < g_font_count) {
    const AFont* f = &g_fonts[it->next++];
    bool seen = false;
    for (const AFont* g = g_fonts; g < f && !seen; g++)
      seen = g->weight == f->weight && g->italic == f->italic &&
             g->index == f->index && strcmp(g->path, f->path) == 0 &&
             g->axes == f->axes &&
             memcmp(g->axis_tag, f->axis_tag, sizeof(f->axis_tag)) == 0 &&
             memcmp(g->axis_value, f->axis_value, sizeof(f->axis_value)) == 0;
    if (!seen)
      return copy_of(f);
  }
  return NULL;
}

ACL_EXPORT void AFont_close(AFont* f) {
  free(f);
}
ACL_EXPORT const char* AFont_getFontFilePath(const AFont* f) {
  return f->path;
}
ACL_EXPORT uint16_t AFont_getWeight(const AFont* f) {
  return f->weight;
}
ACL_EXPORT bool AFont_isItalic(const AFont* f) {
  return f->italic;
}
ACL_EXPORT const char* AFont_getLocale(const AFont* f) {
  return f->locale[0] != '\0' ? f->locale : NULL;
}
ACL_EXPORT size_t AFont_getCollectionIndex(const AFont* f) {
  return f->index;
}
ACL_EXPORT size_t AFont_getAxisCount(const AFont* f) {
  return f->axes;
}
ACL_EXPORT uint32_t AFont_getAxisTag(const AFont* f, uint32_t i) {
  return i < f->axes ? f->axis_tag[i] : 0;
}
ACL_EXPORT float AFont_getAxisValue(const AFont* f, uint32_t i) {
  return i < f->axes ? f->axis_value[i] : 0;
}

ACL_EXPORT AFontMatcher* AFontMatcher_create(void) {
  AFontMatcher* m = calloc(1, sizeof(*m));
  if (m != NULL)
    m->weight = 400;
  return m;
}
ACL_EXPORT void AFontMatcher_destroy(AFontMatcher* m) {
  free(m);
}
ACL_EXPORT void AFontMatcher_setStyle(AFontMatcher* m,
                                      uint16_t weight,
                                      bool italic) {
  m->weight = weight;
  m->italic = italic;
}
// These choose between fonts for the same characters, which a match here does
// not do.
ACL_EXPORT void AFontMatcher_setLocales(AFontMatcher* m, const char* tags) {
  (void)m;
  (void)tags;
}
ACL_EXPORT void AFontMatcher_setFamilyVariant(AFontMatcher* m,
                                              uint32_t variant) {
  (void)m;
  (void)variant;
}
// The font of the family nearest to the style, the slant before the weight. A
// family fonts.xml does not name gets the default one, its first. Null only
// where there are no fonts at all.
ACL_EXPORT AFont* AFontMatcher_match(const AFontMatcher* m,
                                     const char* family,
                                     const uint16_t* text,
                                     uint32_t length,
                                     uint32_t* run) {
  (void)text;
  pthread_once(&g_once, load);
  if (run != NULL)
    *run = length;
  if (g_font_count == 0)
    return NULL;
  int weight = m->weight;
  const char* want = family != NULL ? family : "";
  for (size_t i = 0; i < g_alias_count; i++) {
    if (strcmp(g_aliases[i].name, want) == 0) {
      want = g_aliases[i].to;
      if (g_aliases[i].weight != 0)
        weight = g_aliases[i].weight;
      break;
    }
  }
  bool known = false;
  for (size_t i = 0; i < g_font_count && !known; i++)
    known = strcmp(g_fonts[i].family, want) == 0;
  if (!known)
    want = g_fonts[0].family;
  const AFont* best = NULL;
  int best_score = 0;
  for (size_t i = 0; i < g_font_count; i++) {
    const AFont* f = &g_fonts[i];
    if (strcmp(f->family, want) != 0)
      continue;
    const int score =
        abs(f->weight - weight) + (f->italic != m->italic ? 2000 : 0);
    if (best == NULL || score < best_score) {
      best = f;
      best_score = score;
    }
  }
  return copy_of(best);
}
