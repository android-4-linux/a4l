// SPDX-License-Identifier: Apache-2.0
// Provenance: signatures and error values from the NDK <media/NdkMediaCodec.h>,
// <media/NdkMediaExtractor.h>, <media/NdkMediaFormat.h>,
// <media/NdkImageReader.h>, <media/NdkImage.h> and <media/NdkMediaError.h>
// stable API (AOSP, Apache-2.0). No GPL-3.0 sources.
//
// Staged as bionic libmediandk.so. An app's native library that DT_NEEDs it
// does not load at all without one, and takes with it whatever else the
// library does: Spotify's libfull-jni-spotify.so holds its sign-in and its
// playback, and needs AMediaCodec and AMediaFormat.
//
// AImageReader is a4l's buffer queue (acl_image_reader.h, through
// libandroid.so). A WebView drawing with Vulkan takes its video frames from
// one, as AHardwareBuffers. A frame is a GPU buffer only: the calls that map
// an image's planes are not here.
//
// AMediaFormat is whole: a list of typed values by key. AMediaCodec has no
// codec behind it yet. The create functions return NULL, which the NDK
// documents for a codec that cannot be made, and every call says so once on
// stderr, so a run shows what an app asks for. AOSP's own libmediandk is a
// device library (Binder, mediaserver) and cannot stand in here.
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "acl_image_reader.h"

#define EXPORT __attribute__((visibility("default")))

typedef int32_t media_status_t;
#define AMEDIA_OK 0
#define AMEDIA_ERROR_UNSUPPORTED (-10002)
#define AMEDIA_ERROR_INVALID_OBJECT (-10003)
#define AMEDIA_ERROR_INVALID_PARAMETER (-10004)

static void say(const char* fmt, ...) {
  char line[256];
  int n = snprintf(line, sizeof line, "acl.mediandk: ");
  va_list ap;
  va_start(ap, fmt);
  n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
  va_end(ap);
  if (n > (int)sizeof line - 2)
    n = (int)sizeof line - 2;
  line[n++] = '\n';
  (void)!write(2, line, (size_t)n);
}

// ── AMediaFormat ────────────────────────────────────────────────────────────
enum { kInt32, kInt64, kFloat, kString, kBuffer };

typedef struct Entry {
  struct Entry* next;
  char* key;
  int type;
  union {
    int32_t i32;
    int64_t i64;
    float f;
  } v;
  void* data;  // kString: NUL-terminated; kBuffer: size bytes
  size_t size;
} Entry;

typedef struct AMediaFormat {
  Entry* head;
  char* text;  // AMediaFormat_toString's result, owned here
} AMediaFormat;

static Entry* find(const AMediaFormat* f, const char* key) {
  if (f == NULL || key == NULL)
    return NULL;
  for (Entry* e = f->head; e != NULL; e = e->next)
    if (strcmp(e->key, key) == 0)
      return e;
  return NULL;
}

// The entry for key, made if absent, with any old value released.
static Entry* slot(AMediaFormat* f, const char* key, int type) {
  if (f == NULL || key == NULL)
    return NULL;
  Entry* e = find(f, key);
  if (e == NULL) {
    e = calloc(1, sizeof *e);
    if (e == NULL)
      return NULL;
    e->key = strdup(key);
    if (e->key == NULL) {
      free(e);
      return NULL;
    }
    e->next = f->head;
    f->head = e;
  }
  free(e->data);
  e->data = NULL;
  e->size = 0;
  e->type = type;
  return e;
}

EXPORT AMediaFormat* AMediaFormat_new(void) {
  return calloc(1, sizeof(AMediaFormat));
}

EXPORT media_status_t AMediaFormat_delete(AMediaFormat* f) {
  if (f == NULL)
    return AMEDIA_OK;
  for (Entry* e = f->head; e != NULL;) {
    Entry* next = e->next;
    free(e->key);
    free(e->data);
    free(e);
    e = next;
  }
  free(f->text);
  free(f);
  return AMEDIA_OK;
}

EXPORT void AMediaFormat_setInt32(AMediaFormat* f, const char* key, int32_t v) {
  Entry* e = slot(f, key, kInt32);
  if (e != NULL)
    e->v.i32 = v;
}

EXPORT void AMediaFormat_setInt64(AMediaFormat* f, const char* key, int64_t v) {
  Entry* e = slot(f, key, kInt64);
  if (e != NULL)
    e->v.i64 = v;
}

EXPORT void AMediaFormat_setFloat(AMediaFormat* f, const char* key, float v) {
  Entry* e = slot(f, key, kFloat);
  if (e != NULL)
    e->v.f = v;
}

EXPORT void AMediaFormat_setString(AMediaFormat* f,
                                   const char* key,
                                   const char* v) {
  if (v == NULL)
    return;
  char* copy = strdup(v);
  if (copy == NULL)
    return;
  Entry* e = slot(f, key, kString);
  if (e == NULL) {
    free(copy);
    return;
  }
  e->data = copy;
  e->size = strlen(copy);
}

EXPORT void AMediaFormat_setBuffer(AMediaFormat* f,
                                   const char* key,
                                   const void* data,
                                   size_t size) {
  if (data == NULL && size != 0)
    return;
  void* copy = malloc(size != 0 ? size : 1);
  if (copy == NULL)
    return;
  if (size != 0)
    memcpy(copy, data, size);
  Entry* e = slot(f, key, kBuffer);
  if (e == NULL) {
    free(copy);
    return;
  }
  e->data = copy;
  e->size = size;
}

EXPORT bool AMediaFormat_getInt32(AMediaFormat* f,
                                  const char* key,
                                  int32_t* out) {
  const Entry* e = find(f, key);
  if (e == NULL || e->type != kInt32 || out == NULL)
    return false;
  *out = e->v.i32;
  return true;
}

EXPORT bool AMediaFormat_getInt64(AMediaFormat* f,
                                  const char* key,
                                  int64_t* out) {
  const Entry* e = find(f, key);
  if (e == NULL || e->type != kInt64 || out == NULL)
    return false;
  *out = e->v.i64;
  return true;
}

EXPORT bool AMediaFormat_getFloat(AMediaFormat* f,
                                  const char* key,
                                  float* out) {
  const Entry* e = find(f, key);
  if (e == NULL || e->type != kFloat || out == NULL)
    return false;
  *out = e->v.f;
  return true;
}

// The string stays the format's until the key is set again or the format is
// deleted, as the NDK has it.
EXPORT bool AMediaFormat_getString(AMediaFormat* f,
                                   const char* key,
                                   const char** out) {
  const Entry* e = find(f, key);
  if (e == NULL || e->type != kString || out == NULL)
    return false;
  *out = e->data;
  return true;
}

EXPORT bool AMediaFormat_getBuffer(AMediaFormat* f,
                                   const char* key,
                                   void** data,
                                   size_t* size) {
  const Entry* e = find(f, key);
  if (e == NULL || e->type != kBuffer || data == NULL || size == NULL)
    return false;
  *data = e->data;
  *size = e->size;
  return true;
}

EXPORT const char* AMediaFormat_toString(AMediaFormat* f) {
  if (f == NULL)
    return "";
  size_t cap = 64;
  for (const Entry* e = f->head; e != NULL; e = e->next)
    cap += strlen(e->key) + 48 + (e->type == kString ? e->size : 0);
  char* s = malloc(cap);
  if (s == NULL)
    return "";
  size_t n = 0;
  s[0] = '\0';
  for (const Entry* e = f->head; e != NULL; e = e->next) {
    const char* sep = n != 0 ? ", " : "";
    int w = 0;
    switch (e->type) {
      case kInt32:
        w = snprintf(s + n, cap - n, "%s%s: int32(%d)", sep, e->key, e->v.i32);
        break;
      case kInt64:
        w = snprintf(s + n, cap - n, "%s%s: int64(%lld)", sep, e->key,
                     (long long)e->v.i64);
        break;
      case kFloat:
        w = snprintf(s + n, cap - n, "%s%s: float(%f)", sep, e->key,
                     (double)e->v.f);
        break;
      case kString:
        w = snprintf(s + n, cap - n, "%s%s: string(%s)", sep, e->key,
                     (const char*)e->data);
        break;
      default:
        w = snprintf(s + n, cap - n, "%s%s: data(%zu bytes)", sep, e->key,
                     e->size);
        break;
    }
    if (w < 0 || (size_t)w >= cap - n)
      break;
    n += (size_t)w;
  }
  free(f->text);
  f->text = s;
  return s;
}

// ── AMEDIAFORMAT_KEY_*: the key names, as <media/NdkMediaFormat.h> declares
// them and with the values MediaFormat.java gives them. An app's library
// imports these as data, so one that is missing stops the library loading.
EXPORT const char* AMEDIAFORMAT_KEY_AAC_DRC_ATTENUATION_FACTOR =
    "aac-drc-cut-level";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_DRC_BOOST_FACTOR =
    "aac-drc-boost-level";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_DRC_HEAVY_COMPRESSION =
    "aac-drc-heavy-compression";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_DRC_TARGET_REFERENCE_LEVEL =
    "aac-target-ref-level";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_ENCODED_TARGET_LEVEL =
    "aac-encoded-target-level";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_MAX_OUTPUT_CHANNEL_COUNT =
    "aac-max-output-channel_count";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_PROFILE = "aac-profile";
EXPORT const char* AMEDIAFORMAT_KEY_AAC_SBR_MODE = "aac-sbr-mode";
EXPORT const char* AMEDIAFORMAT_KEY_ALBUM = "album";
EXPORT const char* AMEDIAFORMAT_KEY_ALBUMART = "albumart";
EXPORT const char* AMEDIAFORMAT_KEY_ALBUMARTIST = "albumartist";
EXPORT const char* AMEDIAFORMAT_KEY_ARTIST = "artist";
EXPORT const char* AMEDIAFORMAT_KEY_AUDIO_PRESENTATION_INFO =
    "audio-presentation-info";
EXPORT const char* AMEDIAFORMAT_KEY_AUDIO_PRESENTATION_PRESENTATION_ID =
    "audio-presentation-presentation-id";
EXPORT const char* AMEDIAFORMAT_KEY_AUDIO_PRESENTATION_PROGRAM_ID =
    "audio-presentation-program-id";
EXPORT const char* AMEDIAFORMAT_KEY_AUDIO_SESSION_ID = "audio-session-id";
EXPORT const char* AMEDIAFORMAT_KEY_AUTHOR = "author";
EXPORT const char* AMEDIAFORMAT_KEY_BITRATE_MODE = "bitrate-mode";
EXPORT const char* AMEDIAFORMAT_KEY_BITS_PER_SAMPLE = "bits-per-sample";
EXPORT const char* AMEDIAFORMAT_KEY_BIT_RATE = "bitrate";
EXPORT const char* AMEDIAFORMAT_KEY_CAPTURE_RATE = "capture-rate";
EXPORT const char* AMEDIAFORMAT_KEY_CDTRACKNUMBER = "cdtracknum";
EXPORT const char* AMEDIAFORMAT_KEY_CHANNEL_COUNT = "channel-count";
EXPORT const char* AMEDIAFORMAT_KEY_CHANNEL_MASK = "channel-mask";
EXPORT const char* AMEDIAFORMAT_KEY_COLOR_FORMAT = "color-format";
EXPORT const char* AMEDIAFORMAT_KEY_COLOR_RANGE = "color-range";
EXPORT const char* AMEDIAFORMAT_KEY_COLOR_STANDARD = "color-standard";
EXPORT const char* AMEDIAFORMAT_KEY_COLOR_TRANSFER = "color-transfer";
EXPORT const char* AMEDIAFORMAT_KEY_COMPILATION = "compilation";
EXPORT const char* AMEDIAFORMAT_KEY_COMPLEXITY = "complexity";
EXPORT const char* AMEDIAFORMAT_KEY_COMPOSER = "composer";
EXPORT const char* AMEDIAFORMAT_KEY_CREATE_INPUT_SURFACE_SUSPENDED =
    "create-input-buffers-suspended";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_DEFAULT_IV_SIZE =
    "crypto-default-iv-size";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_ENCRYPTED_BYTE_BLOCK =
    "crypto-encrypted-byte-block";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_ENCRYPTED_SIZES =
    "crypto-encrypted-sizes";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_IV = "crypto-iv";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_KEY = "crypto-key";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_MODE = "crypto-mode";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_PLAIN_SIZES = "crypto-plain-sizes";
EXPORT const char* AMEDIAFORMAT_KEY_CRYPTO_SKIP_BYTE_BLOCK =
    "crypto-skip-byte-block";
EXPORT const char* AMEDIAFORMAT_KEY_CSD = "csd";
EXPORT const char* AMEDIAFORMAT_KEY_CSD_0 = "csd-0";
EXPORT const char* AMEDIAFORMAT_KEY_CSD_1 = "csd-1";
EXPORT const char* AMEDIAFORMAT_KEY_CSD_2 = "csd-2";
EXPORT const char* AMEDIAFORMAT_KEY_CSD_AVC = "csd-avc";
EXPORT const char* AMEDIAFORMAT_KEY_CSD_HEVC = "csd-hevc";
EXPORT const char* AMEDIAFORMAT_KEY_D263 = "d263";
EXPORT const char* AMEDIAFORMAT_KEY_DATE = "date";
EXPORT const char* AMEDIAFORMAT_KEY_DISCNUMBER = "discnum";
EXPORT const char* AMEDIAFORMAT_KEY_DISPLAY_CROP = "crop";
EXPORT const char* AMEDIAFORMAT_KEY_DISPLAY_HEIGHT = "display-height";
EXPORT const char* AMEDIAFORMAT_KEY_DISPLAY_WIDTH = "display-width";
EXPORT const char* AMEDIAFORMAT_KEY_DURATION = "durationUs";
EXPORT const char* AMEDIAFORMAT_KEY_ENCODER_DELAY = "encoder-delay";
EXPORT const char* AMEDIAFORMAT_KEY_ENCODER_PADDING = "encoder-padding";
EXPORT const char* AMEDIAFORMAT_KEY_ESDS = "esds";
EXPORT const char* AMEDIAFORMAT_KEY_EXIF_OFFSET = "exif-offset";
EXPORT const char* AMEDIAFORMAT_KEY_EXIF_SIZE = "exif-size";
EXPORT const char* AMEDIAFORMAT_KEY_FLAC_COMPRESSION_LEVEL =
    "flac-compression-level";
EXPORT const char* AMEDIAFORMAT_KEY_FRAME_COUNT = "frame-count";
EXPORT const char* AMEDIAFORMAT_KEY_FRAME_RATE = "frame-rate";
EXPORT const char* AMEDIAFORMAT_KEY_GENRE = "genre";
EXPORT const char* AMEDIAFORMAT_KEY_GRID_COLUMNS = "grid-cols";
EXPORT const char* AMEDIAFORMAT_KEY_GRID_ROWS = "grid-rows";
EXPORT const char* AMEDIAFORMAT_KEY_HAPTIC_CHANNEL_COUNT =
    "haptic-channel-count";
EXPORT const char* AMEDIAFORMAT_KEY_HDR10_PLUS_INFO = "hdr10-plus-info";
EXPORT const char* AMEDIAFORMAT_KEY_HDR_STATIC_INFO = "hdr-static-info";
EXPORT const char* AMEDIAFORMAT_KEY_HEIGHT = "height";
EXPORT const char* AMEDIAFORMAT_KEY_ICC_PROFILE = "icc-profile";
EXPORT const char* AMEDIAFORMAT_KEY_INTRA_REFRESH_PERIOD =
    "intra-refresh-period";
EXPORT const char* AMEDIAFORMAT_KEY_IS_ADTS = "is-adts";
EXPORT const char* AMEDIAFORMAT_KEY_IS_AUTOSELECT = "is-autoselect";
EXPORT const char* AMEDIAFORMAT_KEY_IS_DEFAULT = "is-default";
EXPORT const char* AMEDIAFORMAT_KEY_IS_FORCED_SUBTITLE = "is-forced-subtitle";
EXPORT const char* AMEDIAFORMAT_KEY_IS_SYNC_FRAME = "is-sync-frame";
EXPORT const char* AMEDIAFORMAT_KEY_I_FRAME_INTERVAL = "i-frame-interval";
EXPORT const char* AMEDIAFORMAT_KEY_LANGUAGE = "language";
EXPORT const char* AMEDIAFORMAT_KEY_LAST_SAMPLE_INDEX_IN_CHUNK =
    "last-sample-index-in-chunk";
EXPORT const char* AMEDIAFORMAT_KEY_LATENCY = "latency";
EXPORT const char* AMEDIAFORMAT_KEY_LEVEL = "level";
EXPORT const char* AMEDIAFORMAT_KEY_LOCATION = "location";
EXPORT const char* AMEDIAFORMAT_KEY_LOOP = "loop";
EXPORT const char* AMEDIAFORMAT_KEY_LOW_LATENCY = "low-latency";
EXPORT const char* AMEDIAFORMAT_KEY_LYRICIST = "lyricist";
EXPORT const char* AMEDIAFORMAT_KEY_MANUFACTURER = "manufacturer";
EXPORT const char* AMEDIAFORMAT_KEY_MAX_BIT_RATE = "max-bitrate";
EXPORT const char* AMEDIAFORMAT_KEY_MAX_FPS_TO_ENCODER = "max-fps-to-encoder";
EXPORT const char* AMEDIAFORMAT_KEY_MAX_HEIGHT = "max-height";
EXPORT const char* AMEDIAFORMAT_KEY_MAX_INPUT_SIZE = "max-input-size";
EXPORT const char* AMEDIAFORMAT_KEY_MAX_PTS_GAP_TO_ENCODER =
    "max-pts-gap-to-encoder";
EXPORT const char* AMEDIAFORMAT_KEY_MAX_WIDTH = "max-width";
EXPORT const char* AMEDIAFORMAT_KEY_MIME = "mime";
EXPORT const char* AMEDIAFORMAT_KEY_MPEG2_STREAM_HEADER = "mpeg2-stream-header";
EXPORT const char* AMEDIAFORMAT_KEY_MPEGH_COMPATIBLE_SETS =
    "mpegh-compatible-sets";
EXPORT const char* AMEDIAFORMAT_KEY_MPEGH_PROFILE_LEVEL_INDICATION =
    "mpegh-profile-level-indication";
EXPORT const char* AMEDIAFORMAT_KEY_MPEGH_REFERENCE_CHANNEL_LAYOUT =
    "mpegh-reference-channel-layout";
EXPORT const char* AMEDIAFORMAT_KEY_MPEG_USER_DATA = "mpeg-user-data";
EXPORT const char* AMEDIAFORMAT_KEY_OPERATING_RATE = "operating-rate";
EXPORT const char* AMEDIAFORMAT_KEY_PCM_BIG_ENDIAN = "pcm-big-endian";
EXPORT const char* AMEDIAFORMAT_KEY_PCM_ENCODING = "pcm-encoding";
EXPORT const char* AMEDIAFORMAT_KEY_PICTURE_TYPE = "picture-type";
EXPORT const char* AMEDIAFORMAT_KEY_PRIORITY = "priority";
EXPORT const char* AMEDIAFORMAT_KEY_PROFILE = "profile";
EXPORT const char* AMEDIAFORMAT_KEY_PSSH = "pssh";
EXPORT const char* AMEDIAFORMAT_KEY_PUSH_BLANK_BUFFERS_ON_STOP =
    "push-blank-buffers-on-shutdown";
EXPORT const char* AMEDIAFORMAT_KEY_REPEAT_PREVIOUS_FRAME_AFTER =
    "repeat-previous-frame-after";
EXPORT const char* AMEDIAFORMAT_KEY_ROTATION = "rotation-degrees";
EXPORT const char* AMEDIAFORMAT_KEY_SAMPLE_FILE_OFFSET = "sample-file-offset";
EXPORT const char* AMEDIAFORMAT_KEY_SAMPLE_RATE = "sample-rate";
EXPORT const char* AMEDIAFORMAT_KEY_SAMPLE_TIME_BEFORE_APPEND =
    "sample-time-before-append";
EXPORT const char* AMEDIAFORMAT_KEY_SAR_HEIGHT = "sar-height";
EXPORT const char* AMEDIAFORMAT_KEY_SAR_WIDTH = "sar-width";
EXPORT const char* AMEDIAFORMAT_KEY_SEI = "sei";
EXPORT const char* AMEDIAFORMAT_KEY_SLICE_HEIGHT = "slice-height";
EXPORT const char* AMEDIAFORMAT_KEY_SLOW_MOTION_MARKERS = "slow-motion-markers";
EXPORT const char* AMEDIAFORMAT_KEY_STRIDE = "stride";
EXPORT const char* AMEDIAFORMAT_KEY_TARGET_TIME = "target-time";
EXPORT const char* AMEDIAFORMAT_KEY_TEMPORAL_LAYERING = "ts-schema";
EXPORT const char* AMEDIAFORMAT_KEY_TEMPORAL_LAYER_COUNT =
    "temporal-layer-count";
EXPORT const char* AMEDIAFORMAT_KEY_TEMPORAL_LAYER_ID = "temporal-layer-id";
EXPORT const char* AMEDIAFORMAT_KEY_TEXT_FORMAT_DATA = "text-format-data";
EXPORT const char* AMEDIAFORMAT_KEY_THUMBNAIL_CSD_AV1C = "thumbnail-csd-av1c";
EXPORT const char* AMEDIAFORMAT_KEY_THUMBNAIL_CSD_HEVC = "thumbnail-csd-hevc";
EXPORT const char* AMEDIAFORMAT_KEY_THUMBNAIL_HEIGHT = "thumbnail-height";
EXPORT const char* AMEDIAFORMAT_KEY_THUMBNAIL_TIME = "thumbnail-time";
EXPORT const char* AMEDIAFORMAT_KEY_THUMBNAIL_WIDTH = "thumbnail-width";
EXPORT const char* AMEDIAFORMAT_KEY_TILE_HEIGHT = "tile-height";
EXPORT const char* AMEDIAFORMAT_KEY_TILE_WIDTH = "tile-width";
EXPORT const char* AMEDIAFORMAT_KEY_TIME_US = "timeUs";
EXPORT const char* AMEDIAFORMAT_KEY_TITLE = "title";
EXPORT const char* AMEDIAFORMAT_KEY_TRACK_ID = "track-id";
EXPORT const char* AMEDIAFORMAT_KEY_TRACK_INDEX = "track-index";
EXPORT const char* AMEDIAFORMAT_KEY_VALID_SAMPLES = "valid-samples";
EXPORT const char* AMEDIAFORMAT_KEY_VIDEO_ENCODING_STATISTICS_LEVEL =
    "video-encoding-statistics-level";
EXPORT const char* AMEDIAFORMAT_KEY_VIDEO_QP_AVERAGE = "video-qp-average";
EXPORT const char* AMEDIAFORMAT_KEY_WIDTH = "width";
EXPORT const char* AMEDIAFORMAT_KEY_XMP_OFFSET = "xmp-offset";
EXPORT const char* AMEDIAFORMAT_KEY_XMP_SIZE = "xmp-size";
EXPORT const char* AMEDIAFORMAT_KEY_YEAR = "year";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_B_MAX = "video-qp-b-max";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_B_MIN = "video-qp-b-min";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_I_MAX = "video-qp-i-max";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_I_MIN = "video-qp-i-min";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_MAX = "video-qp-max";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_MIN = "video-qp-min";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_P_MAX = "video-qp-p-max";
EXPORT const char* AMEDIAFORMAT_VIDEO_QP_P_MIN = "video-qp-p-min";

// ── AMediaCodec: no codec yet ───────────────────────────────────────────────
typedef struct AMediaCodec AMediaCodec;
typedef struct AMediaCrypto AMediaCrypto;
typedef struct ANativeWindow ANativeWindow;
typedef struct {
  int32_t offset;
  int32_t size;
  int64_t presentationTimeUs;
  uint32_t flags;
} AMediaCodecBufferInfo;

EXPORT AMediaCodec* AMediaCodec_createDecoderByType(const char* mime) {
  say("AMediaCodec_createDecoderByType(%s): no codec, NULL",
      mime != NULL ? mime : "(null)");
  return NULL;
}

EXPORT AMediaCodec* AMediaCodec_createEncoderByType(const char* mime) {
  say("AMediaCodec_createEncoderByType(%s): no codec, NULL",
      mime != NULL ? mime : "(null)");
  return NULL;
}

EXPORT AMediaCodec* AMediaCodec_createCodecByName(const char* name) {
  say("AMediaCodec_createCodecByName(%s): no codec, NULL",
      name != NULL ? name : "(null)");
  return NULL;
}

// No AMediaCodec is ever made, so each of these is reached with NULL or not
// at all.
#define NO_CODEC(name)    \
  say(name ": no codec"); \
  return AMEDIA_ERROR_INVALID_OBJECT

EXPORT media_status_t AMediaCodec_delete(AMediaCodec* c) {
  (void)c;
  return AMEDIA_OK;
}

EXPORT media_status_t AMediaCodec_configure(AMediaCodec* c,
                                            const AMediaFormat* format,
                                            ANativeWindow* surface,
                                            AMediaCrypto* crypto,
                                            uint32_t flags) {
  (void)c, (void)format, (void)surface, (void)crypto, (void)flags;
  NO_CODEC("AMediaCodec_configure");
}

EXPORT media_status_t AMediaCodec_start(AMediaCodec* c) {
  (void)c;
  NO_CODEC("AMediaCodec_start");
}

EXPORT media_status_t AMediaCodec_stop(AMediaCodec* c) {
  (void)c;
  NO_CODEC("AMediaCodec_stop");
}

EXPORT media_status_t AMediaCodec_flush(AMediaCodec* c) {
  (void)c;
  NO_CODEC("AMediaCodec_flush");
}

EXPORT uint8_t* AMediaCodec_getInputBuffer(AMediaCodec* c,
                                           size_t idx,
                                           size_t* out_size) {
  (void)c, (void)idx;
  if (out_size != NULL)
    *out_size = 0;
  say("AMediaCodec_getInputBuffer: no codec");
  return NULL;
}

EXPORT uint8_t* AMediaCodec_getOutputBuffer(AMediaCodec* c,
                                            size_t idx,
                                            size_t* out_size) {
  (void)c, (void)idx;
  if (out_size != NULL)
    *out_size = 0;
  say("AMediaCodec_getOutputBuffer: no codec");
  return NULL;
}

EXPORT ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec* c,
                                              int64_t timeoutUs) {
  (void)c, (void)timeoutUs;
  NO_CODEC("AMediaCodec_dequeueInputBuffer");
}

EXPORT media_status_t AMediaCodec_queueInputBuffer(AMediaCodec* c,
                                                   size_t idx,
                                                   off_t offset,
                                                   size_t size,
                                                   uint64_t time,
                                                   uint32_t flags) {
  (void)c, (void)idx, (void)offset, (void)size, (void)time, (void)flags;
  NO_CODEC("AMediaCodec_queueInputBuffer");
}

EXPORT ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec* c,
                                               AMediaCodecBufferInfo* info,
                                               int64_t timeoutUs) {
  (void)c, (void)info, (void)timeoutUs;
  NO_CODEC("AMediaCodec_dequeueOutputBuffer");
}

EXPORT AMediaFormat* AMediaCodec_getOutputFormat(AMediaCodec* c) {
  (void)c;
  say("AMediaCodec_getOutputFormat: no codec");
  return NULL;
}

EXPORT media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec* c,
                                                      size_t idx,
                                                      bool render) {
  (void)c, (void)idx, (void)render;
  NO_CODEC("AMediaCodec_releaseOutputBuffer");
}

// The rest of <media/NdkMediaCodec.h>. A library that imports one of these and
// finds it missing does not load: Spotify 9's liborbit-jni-spotify.so imports
// AMediaCodec_releaseOutputBufferAtTime beside the calls above.
EXPORT media_status_t
AMediaCodec_releaseOutputBufferAtTime(AMediaCodec* c,
                                      size_t idx,
                                      int64_t timestampNs) {
  (void)c, (void)idx, (void)timestampNs;
  NO_CODEC("AMediaCodec_releaseOutputBufferAtTime");
}

EXPORT media_status_t AMediaCodec_setOutputSurface(AMediaCodec* c,
                                                   ANativeWindow* surface) {
  (void)c, (void)surface;
  NO_CODEC("AMediaCodec_setOutputSurface");
}

EXPORT media_status_t AMediaCodec_setParameters(AMediaCodec* c,
                                                const AMediaFormat* params) {
  (void)c, (void)params;
  NO_CODEC("AMediaCodec_setParameters");
}

EXPORT media_status_t AMediaCodec_createInputSurface(AMediaCodec* c,
                                                     ANativeWindow** surface) {
  (void)c;
  if (surface != NULL)
    *surface = NULL;
  NO_CODEC("AMediaCodec_createInputSurface");
}

EXPORT media_status_t
AMediaCodec_createPersistentInputSurface(ANativeWindow** surface) {
  if (surface != NULL)
    *surface = NULL;
  NO_CODEC("AMediaCodec_createPersistentInputSurface");
}

EXPORT media_status_t AMediaCodec_setInputSurface(AMediaCodec* c,
                                                  ANativeWindow* surface) {
  (void)c, (void)surface;
  NO_CODEC("AMediaCodec_setInputSurface");
}

EXPORT media_status_t AMediaCodec_signalEndOfInputStream(AMediaCodec* c) {
  (void)c;
  NO_CODEC("AMediaCodec_signalEndOfInputStream");
}

EXPORT AMediaFormat* AMediaCodec_getInputFormat(AMediaCodec* c) {
  (void)c;
  say("AMediaCodec_getInputFormat: no codec");
  return NULL;
}

EXPORT AMediaFormat* AMediaCodec_getBufferFormat(AMediaCodec* c, size_t idx) {
  (void)c, (void)idx;
  say("AMediaCodec_getBufferFormat: no codec");
  return NULL;
}

EXPORT media_status_t AMediaCodec_getName(AMediaCodec* c, char** out_name) {
  (void)c;
  if (out_name != NULL)
    *out_name = NULL;
  NO_CODEC("AMediaCodec_getName");
}

// What AMediaCodec_getName gave. It gives none, and free(NULL) is a no-op.
EXPORT void AMediaCodec_releaseName(AMediaCodec* c, char* name) {
  (void)c;
  free(name);
}

// By value: four function pointers.
typedef struct {
  void* onAsyncInputAvailable;
  void* onAsyncOutputAvailable;
  void* onAsyncFormatChanged;
  void* onAsyncError;
} AMediaCodecOnAsyncNotifyCallback;

EXPORT media_status_t
AMediaCodec_setAsyncNotifyCallback(AMediaCodec* c,
                                   AMediaCodecOnAsyncNotifyCallback callback,
                                   void* userdata) {
  (void)c, (void)callback, (void)userdata;
  NO_CODEC("AMediaCodec_setAsyncNotifyCallback");
}

EXPORT media_status_t AMediaCodec_setOnFrameRenderedCallback(AMediaCodec* c,
                                                             void* callback,
                                                             void* userdata) {
  (void)c, (void)callback, (void)userdata;
  NO_CODEC("AMediaCodec_setOnFrameRenderedCallback");
}

EXPORT media_status_t AMediaCodec_releaseCrypto(AMediaCodec* c) {
  (void)c;
  NO_CODEC("AMediaCodec_releaseCrypto");
}

// MediaCodec.CodecException's action codes: 1 is transient, 2 recoverable.
EXPORT bool AMediaCodecActionCode_isRecoverable(int32_t actionCode) {
  return actionCode == 2;
}

EXPORT bool AMediaCodecActionCode_isTransient(int32_t actionCode) {
  return actionCode == 1;
}

// ── AMediaCodecCryptoInfo ───────────────────────────────────────────────────
// Whole, as AMediaFormat is: what an encrypted sample's subsamples are, kept
// and given back. Nothing decrypts with it: there is no codec to queue to.
typedef struct {
  int32_t encryptBlocks;
  int32_t skipBlocks;
} cryptoinfo_pattern_t;

typedef struct AMediaCodecCryptoInfo {
  int numsubsamples;
  uint8_t key[16];
  uint8_t iv[16];
  int mode;  // cryptoinfo_mode_t
  cryptoinfo_pattern_t pattern;
  size_t* clearbytes;      // numsubsamples of them
  size_t* encryptedbytes;  // numsubsamples of them
} AMediaCodecCryptoInfo;

EXPORT AMediaCodecCryptoInfo* AMediaCodecCryptoInfo_new(
    int numsubsamples,
    uint8_t key[16],
    uint8_t iv[16],
    int mode,
    size_t* clearbytes,
    size_t* encryptedbytes) {
  if (numsubsamples < 0 || numsubsamples > (1 << 20))
    return NULL;
  AMediaCodecCryptoInfo* info = calloc(1, sizeof *info);
  if (info == NULL)
    return NULL;
  const size_t n = (size_t)numsubsamples;
  info->clearbytes = calloc(n > 0 ? n : 1, sizeof(size_t));
  info->encryptedbytes = calloc(n > 0 ? n : 1, sizeof(size_t));
  if (info->clearbytes == NULL || info->encryptedbytes == NULL) {
    free(info->clearbytes);
    free(info->encryptedbytes);
    free(info);
    return NULL;
  }
  info->numsubsamples = numsubsamples;
  info->mode = mode;
  if (key != NULL)
    memcpy(info->key, key, 16);
  if (iv != NULL)
    memcpy(info->iv, iv, 16);
  if (clearbytes != NULL)
    memcpy(info->clearbytes, clearbytes, n * sizeof(size_t));
  if (encryptedbytes != NULL)
    memcpy(info->encryptedbytes, encryptedbytes, n * sizeof(size_t));
  return info;
}

EXPORT media_status_t
AMediaCodecCryptoInfo_delete(AMediaCodecCryptoInfo* info) {
  if (info != NULL) {
    free(info->clearbytes);
    free(info->encryptedbytes);
    free(info);
  }
  return AMEDIA_OK;
}

EXPORT void AMediaCodecCryptoInfo_setPattern(AMediaCodecCryptoInfo* info,
                                             cryptoinfo_pattern_t* pattern) {
  if (info != NULL && pattern != NULL)
    info->pattern = *pattern;
}

EXPORT size_t
AMediaCodecCryptoInfo_getNumSubSamples(AMediaCodecCryptoInfo* info) {
  return info != NULL ? (size_t)info->numsubsamples : 0;
}

EXPORT media_status_t AMediaCodecCryptoInfo_getKey(AMediaCodecCryptoInfo* info,
                                                   uint8_t* dst) {
  if (info == NULL)
    return AMEDIA_ERROR_INVALID_OBJECT;
  if (dst == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  memcpy(dst, info->key, 16);
  return AMEDIA_OK;
}

EXPORT media_status_t AMediaCodecCryptoInfo_getIV(AMediaCodecCryptoInfo* info,
                                                  uint8_t* dst) {
  if (info == NULL)
    return AMEDIA_ERROR_INVALID_OBJECT;
  if (dst == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  memcpy(dst, info->iv, 16);
  return AMEDIA_OK;
}

EXPORT int AMediaCodecCryptoInfo_getMode(AMediaCodecCryptoInfo* info) {
  return info != NULL ? info->mode : AMEDIA_ERROR_INVALID_OBJECT;
}

EXPORT media_status_t
AMediaCodecCryptoInfo_getClearBytes(AMediaCodecCryptoInfo* info, size_t* dst) {
  if (info == NULL)
    return AMEDIA_ERROR_INVALID_OBJECT;
  if (dst == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  memcpy(dst, info->clearbytes, (size_t)info->numsubsamples * sizeof(size_t));
  return AMEDIA_OK;
}

EXPORT media_status_t
AMediaCodecCryptoInfo_getEncryptedBytes(AMediaCodecCryptoInfo* info,
                                        size_t* dst) {
  if (info == NULL)
    return AMEDIA_ERROR_INVALID_OBJECT;
  if (dst == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  memcpy(dst, info->encryptedbytes,
         (size_t)info->numsubsamples * sizeof(size_t));
  return AMEDIA_OK;
}

EXPORT media_status_t
AMediaCodec_queueSecureInputBuffer(AMediaCodec* c,
                                   size_t idx,
                                   off_t offset,
                                   AMediaCodecCryptoInfo* info,
                                   uint64_t time,
                                   uint32_t flags) {
  (void)c, (void)idx, (void)offset, (void)info, (void)time, (void)flags;
  NO_CODEC("AMediaCodec_queueSecureInputBuffer");
}

// ── AMediaExtractor: no container reader yet ────────────────────────────────
// An extractor is made, and takes no source: setDataSource* says the format is
// unsupported, so it has no tracks and no samples. That is what the NDK gives
// for a file it cannot read. Without these, a library that imports them does
// not load: Teams' libSlimCV.so (its camera background effects) does, and with
// it went libRtmMediaManagerDyn.so, its whole calling engine.
typedef struct AMediaExtractor {
  int unused;
} AMediaExtractor;
typedef int32_t SeekMode;

EXPORT AMediaExtractor* AMediaExtractor_new(void) {
  return (AMediaExtractor*)calloc(1, sizeof(AMediaExtractor));
}

EXPORT media_status_t AMediaExtractor_delete(AMediaExtractor* x) {
  free(x);
  return AMEDIA_OK;
}

EXPORT media_status_t AMediaExtractor_setDataSourceFd(AMediaExtractor* x,
                                                      int fd,
                                                      off64_t offset,
                                                      off64_t length) {
  (void)fd, (void)offset, (void)length;
  if (x == NULL)
    return AMEDIA_ERROR_INVALID_OBJECT;
  say("AMediaExtractor_setDataSourceFd: no container reader, unsupported");
  return AMEDIA_ERROR_UNSUPPORTED;
}

EXPORT media_status_t AMediaExtractor_setDataSource(AMediaExtractor* x,
                                                    const char* location) {
  if (x == NULL)
    return AMEDIA_ERROR_INVALID_OBJECT;
  say("AMediaExtractor_setDataSource(%s): no container reader, unsupported",
      location != NULL ? location : "(null)");
  return AMEDIA_ERROR_UNSUPPORTED;
}

EXPORT size_t AMediaExtractor_getTrackCount(AMediaExtractor* x) {
  (void)x;
  return 0;
}

EXPORT AMediaFormat* AMediaExtractor_getTrackFormat(AMediaExtractor* x,
                                                    size_t idx) {
  (void)x, (void)idx;
  return NULL;
}

EXPORT media_status_t AMediaExtractor_selectTrack(AMediaExtractor* x,
                                                  size_t idx) {
  (void)idx;
  return x == NULL ? AMEDIA_ERROR_INVALID_OBJECT
                   : AMEDIA_ERROR_INVALID_PARAMETER;
}

EXPORT media_status_t AMediaExtractor_unselectTrack(AMediaExtractor* x,
                                                    size_t idx) {
  (void)idx;
  return x == NULL ? AMEDIA_ERROR_INVALID_OBJECT
                   : AMEDIA_ERROR_INVALID_PARAMETER;
}

EXPORT ssize_t AMediaExtractor_readSampleData(AMediaExtractor* x,
                                              uint8_t* buffer,
                                              size_t capacity) {
  (void)x, (void)buffer, (void)capacity;
  return -1;
}

EXPORT int AMediaExtractor_getSampleTrackIndex(AMediaExtractor* x) {
  (void)x;
  return -1;
}

EXPORT int64_t AMediaExtractor_getSampleTime(AMediaExtractor* x) {
  (void)x;
  return -1;
}

EXPORT bool AMediaExtractor_advance(AMediaExtractor* x) {
  (void)x;
  return false;
}

EXPORT media_status_t AMediaExtractor_seekTo(AMediaExtractor* x,
                                             int64_t seekPosUs,
                                             SeekMode mode) {
  (void)seekPosUs, (void)mode;
  return x == NULL ? AMEDIA_ERROR_INVALID_OBJECT : AMEDIA_ERROR_UNSUPPORTED;
}

// ── AImageReader, AImage ────────────────────────────────────────────────────
#define AMEDIA_ERROR_UNKNOWN (-10000)
#define AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE (-30001)
#define AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED (-30002)

// libandroid.so's, set by the runtime.
extern const struct acl_image_reader_ops* acl_image_reader_ops;

typedef struct ANativeWindow ANativeWindow;
typedef struct AHardwareBuffer AHardwareBuffer;
typedef struct AImageReader AImageReader;
typedef void (*AImageReader_ImageCallback)(void* context, AImageReader* reader);
typedef struct AImageReader_ImageListener {
  void* context;
  AImageReader_ImageCallback onImageAvailable;
} AImageReader_ImageListener;
typedef struct AImageCropRect {
  int32_t left;
  int32_t top;
  int32_t right;
  int32_t bottom;
} AImageCropRect;

struct AImageReader {
  void* host;  // the runtime's reader, and the reader's ANativeWindow
  int32_t width, height, format, max_images;
  pthread_mutex_t lock;  // everything below
  int32_t acquired;
  AImageReader_ImageListener listener;
  int has_thread;
  int stop;
  pthread_t thread;
};
typedef struct AImage {
  AImageReader* reader;
  void* buffer;
  int64_t timestamp_ns;
} AImage;

// The reader's own thread: calls the listener for each frame that arrives,
// as the NDK's reader does from a thread of its own.
static void* image_reader_thread(void* arg) {
  AImageReader* r = (AImageReader*)arg;
  for (;;) {
    const int got = acl_image_reader_ops->wait(r->host, 100);
    pthread_mutex_lock(&r->lock);
    const int stop = r->stop;
    const AImageReader_ImageListener l = r->listener;
    pthread_mutex_unlock(&r->lock);
    if (stop)
      break;
    if (got == 1 && l.onImageAvailable != NULL)
      l.onImageAvailable(l.context, r);
  }
  return NULL;
}

EXPORT media_status_t AImageReader_newWithUsage(int32_t width,
                                                int32_t height,
                                                int32_t format,
                                                uint64_t usage,
                                                int32_t maxImages,
                                                AImageReader** reader) {
  if (reader == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *reader = NULL;
  if (width < 1 || height < 1 || maxImages < 1)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  if (acl_image_reader_ops == NULL)
    return AMEDIA_ERROR_UNKNOWN;
  AImageReader* r = (AImageReader*)calloc(1, sizeof *r);
  if (r == NULL)
    return AMEDIA_ERROR_UNKNOWN;
  r->host = acl_image_reader_ops->create(width, height, usage);
  if (r->host == NULL) {
    free(r);
    return AMEDIA_ERROR_UNKNOWN;
  }
  r->width = width;
  r->height = height;
  r->format = format;
  r->max_images = maxImages;
  pthread_mutex_init(&r->lock, NULL);
  *reader = r;
  return AMEDIA_OK;
}

EXPORT media_status_t AImageReader_new(int32_t width,
                                       int32_t height,
                                       int32_t format,
                                       int32_t maxImages,
                                       AImageReader** reader) {
  // AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, the NDK's default.
  return AImageReader_newWithUsage(width, height, format, 3, maxImages, reader);
}

EXPORT void AImageReader_delete(AImageReader* r) {
  if (r == NULL)
    return;
  pthread_mutex_lock(&r->lock);
  r->stop = 1;
  const int joined = r->has_thread;
  pthread_mutex_unlock(&r->lock);
  if (joined)
    pthread_join(r->thread, NULL);
  acl_image_reader_ops->destroy(r->host);
  pthread_mutex_destroy(&r->lock);
  free(r);
}

EXPORT media_status_t AImageReader_getWindow(AImageReader* r,
                                             ANativeWindow** window) {
  if (r == NULL || window == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *window = (ANativeWindow*)r->host;
  return AMEDIA_OK;
}

EXPORT media_status_t AImageReader_getWidth(const AImageReader* r, int32_t* v) {
  if (r == NULL || v == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *v = r->width;
  return AMEDIA_OK;
}
EXPORT media_status_t AImageReader_getHeight(const AImageReader* r,
                                             int32_t* v) {
  if (r == NULL || v == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *v = r->height;
  return AMEDIA_OK;
}
EXPORT media_status_t AImageReader_getFormat(const AImageReader* r,
                                             int32_t* v) {
  if (r == NULL || v == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *v = r->format;
  return AMEDIA_OK;
}
EXPORT media_status_t AImageReader_getMaxImages(const AImageReader* r,
                                                int32_t* v) {
  if (r == NULL || v == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *v = r->max_images;
  return AMEDIA_OK;
}

EXPORT media_status_t
AImageReader_setImageListener(AImageReader* r,
                              AImageReader_ImageListener* listener) {
  if (r == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  pthread_mutex_lock(&r->lock);
  if (listener != NULL)
    r->listener = *listener;
  else
    memset(&r->listener, 0, sizeof r->listener);
  media_status_t st = AMEDIA_OK;
  if (listener != NULL && !r->has_thread) {
    if (pthread_create(&r->thread, NULL, image_reader_thread, r) == 0)
      r->has_thread = 1;
    else
      st = AMEDIA_ERROR_UNKNOWN;
  }
  pthread_mutex_unlock(&r->lock);
  return st;
}

// The buffers are the producer's, not a pool of the reader's: there is none
// to report as removed.
EXPORT media_status_t AImageReader_setBufferRemovedListener(AImageReader* r,
                                                            void* listener) {
  (void)listener;
  return r == NULL ? AMEDIA_ERROR_INVALID_PARAMETER : AMEDIA_OK;
}

// The reader's queue keeps the newest frame only, so the next image and the
// latest are the same one. A frame is ready when it is queued: no fence.
static media_status_t image_reader_acquire(AImageReader* r,
                                           AImage** image,
                                           int* fence) {
  if (fence != NULL)
    *fence = -1;
  if (r == NULL || image == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *image = NULL;
  pthread_mutex_lock(&r->lock);
  const int full = r->acquired >= r->max_images;
  if (!full)
    ++r->acquired;
  pthread_mutex_unlock(&r->lock);
  if (full)
    return AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED;
  AImage* img = (AImage*)calloc(1, sizeof *img);
  void* buffer = img != NULL ? acl_image_reader_ops->acquire(r->host) : NULL;
  if (buffer == NULL) {
    free(img);
    pthread_mutex_lock(&r->lock);
    --r->acquired;
    pthread_mutex_unlock(&r->lock);
    return img == NULL ? AMEDIA_ERROR_UNKNOWN
                       : AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE;
  }
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  img->reader = r;
  img->buffer = buffer;
  img->timestamp_ns = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
  *image = img;
  return AMEDIA_OK;
}
EXPORT media_status_t AImageReader_acquireNextImage(AImageReader* r,
                                                    AImage** image) {
  return image_reader_acquire(r, image, NULL);
}
EXPORT media_status_t AImageReader_acquireLatestImage(AImageReader* r,
                                                      AImage** image) {
  return image_reader_acquire(r, image, NULL);
}
EXPORT media_status_t AImageReader_acquireNextImageAsync(AImageReader* r,
                                                         AImage** image,
                                                         int* fence) {
  return image_reader_acquire(r, image, fence);
}
EXPORT media_status_t AImageReader_acquireLatestImageAsync(AImageReader* r,
                                                           AImage** image,
                                                           int* fence) {
  return image_reader_acquire(r, image, fence);
}

// An image is deleted before its reader, as the NDK requires.
EXPORT void AImage_delete(AImage* image) {
  if (image == NULL)
    return;
  AImageReader* r = image->reader;
  acl_image_reader_ops->release(r->host, image->buffer);
  pthread_mutex_lock(&r->lock);
  --r->acquired;
  pthread_mutex_unlock(&r->lock);
  free(image);
}
// The fence says when the caller's use of the buffer ends. The buffer is not
// written again, so there is nothing to hold back for it.
EXPORT void AImage_deleteAsync(AImage* image, int releaseFenceFd) {
  if (releaseFenceFd >= 0)
    close(releaseFenceFd);
  AImage_delete(image);
}

EXPORT media_status_t AImage_getHardwareBuffer(const AImage* image,
                                               AHardwareBuffer** buffer) {
  if (image == NULL || buffer == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *buffer = (AHardwareBuffer*)image->buffer;
  return AMEDIA_OK;
}
EXPORT media_status_t AImage_getWidth(const AImage* image, int32_t* width) {
  if (image == NULL || width == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  int32_t h = 0;
  acl_image_reader_ops->picture(image->buffer, width, &h);
  return AMEDIA_OK;
}
EXPORT media_status_t AImage_getHeight(const AImage* image, int32_t* height) {
  if (image == NULL || height == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  int32_t w = 0;
  acl_image_reader_ops->picture(image->buffer, &w, height);
  return AMEDIA_OK;
}
EXPORT media_status_t AImage_getFormat(const AImage* image, int32_t* format) {
  if (image == NULL || format == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *format = image->reader->format;
  return AMEDIA_OK;
}
EXPORT media_status_t AImage_getCropRect(const AImage* image,
                                         AImageCropRect* rect) {
  if (image == NULL || rect == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  rect->left = 0;
  rect->top = 0;
  acl_image_reader_ops->picture(image->buffer, &rect->right, &rect->bottom);
  return AMEDIA_OK;
}
EXPORT media_status_t AImage_getTimestamp(const AImage* image,
                                          int64_t* timestampNs) {
  if (image == NULL || timestampNs == NULL)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  *timestampNs = image->timestamp_ns;
  return AMEDIA_OK;
}

// ── AMediaDrm, AMediaCrypto ─────────────────────────────────────────────────
// There is no DRM scheme here, as on a device with no DRM plugin: none is
// supported, no object can be made, and a call on one anyway is refused. The
// functions are here because a library that names them does not load without
// them: Firefox's libxul.so is the whole browser engine. The arguments of the
// refused calls are not read, so they are not named.
EXPORT bool AMediaDrm_isCryptoSchemeSupported(const uint8_t* uuid,
                                              const char* mime) {
  (void)uuid;
  (void)mime;
  return false;
}
EXPORT void* AMediaDrm_createByUUID(const uint8_t* uuid) {
  (void)uuid;
  return NULL;
}
EXPORT void AMediaDrm_release(void* drm) {
  (void)drm;
}
EXPORT bool AMediaCrypto_isCryptoSchemeSupported(const uint8_t* uuid) {
  (void)uuid;
  return false;
}
EXPORT bool AMediaCrypto_requiresSecureDecoderComponent(const char* mime) {
  (void)mime;
  return false;
}
EXPORT void* AMediaCrypto_new(const uint8_t* uuid,
                              const void* data,
                              size_t size) {
  (void)uuid;
  (void)data;
  (void)size;
  return NULL;
}
EXPORT void AMediaCrypto_delete(void* crypto) {
  (void)crypto;
}
#define DRM_REFUSED(name)                            \
  EXPORT media_status_t name(void* drm) {            \
    return drm == NULL ? AMEDIA_ERROR_INVALID_OBJECT \
                       : AMEDIA_ERROR_UNSUPPORTED;   \
  }
DRM_REFUSED(AMediaDrm_setOnEventListener)
DRM_REFUSED(AMediaDrm_setOnExpirationUpdateListener)
DRM_REFUSED(AMediaDrm_setOnKeysChangeListener)
DRM_REFUSED(AMediaDrm_openSession)
DRM_REFUSED(AMediaDrm_closeSession)
DRM_REFUSED(AMediaDrm_getKeyRequest)
DRM_REFUSED(AMediaDrm_getKeyRequestWithDefaultUrlAndType)
DRM_REFUSED(AMediaDrm_provideKeyResponse)
DRM_REFUSED(AMediaDrm_restoreKeys)
DRM_REFUSED(AMediaDrm_removeKeys)
DRM_REFUSED(AMediaDrm_queryKeyStatus)
DRM_REFUSED(AMediaDrm_getProvisionRequest)
DRM_REFUSED(AMediaDrm_provideProvisionResponse)
DRM_REFUSED(AMediaDrm_getSecureStops)
DRM_REFUSED(AMediaDrm_releaseSecureStops)
DRM_REFUSED(AMediaDrm_getPropertyString)
DRM_REFUSED(AMediaDrm_getPropertyByteArray)
DRM_REFUSED(AMediaDrm_setPropertyString)
DRM_REFUSED(AMediaDrm_setPropertyByteArray)
DRM_REFUSED(AMediaDrm_encrypt)
DRM_REFUSED(AMediaDrm_decrypt)
DRM_REFUSED(AMediaDrm_sign)
DRM_REFUSED(AMediaDrm_verify)
