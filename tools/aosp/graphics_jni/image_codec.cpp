// SPDX-License-Identifier: Apache-2.0
// Provenance: the rules of <android/imagedecoder.h>, as AOSP's
// libs/hwui/hwui/ImageDecoder.cpp and utils/Color.cpp (Apache-2.0) carry them
// out on Skia's SkAndroidCodec. No GPL-3.0 sources.
//
// The decoder behind the NDK's AImageDecoder (image_codec.h). One picture: of
// an animation, the first frame.
#include "image_codec.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <utility>

#include "codec/SkAndroidCodec.h"
#include "codec/SkCodec.h"
#include "codec/SkEncodedOrigin.h"
#include "core/SkBitmap.h"
#include "core/SkCanvas.h"
#include "core/SkColorSpace.h"
#include "core/SkImage.h"
#include "core/SkImageInfo.h"
#include "core/SkMatrix.h"
#include "core/SkPaint.h"
#include "core/SkSamplingOptions.h"
#include "core/SkStream.h"

namespace {

// <android/imagedecoder.h>
constexpr int kSuccess = 0, kIncomplete = -1, kError = -2,
              kInvalidConversion = -3, kInvalidScale = -4, kBadParameter = -5,
              kInvalidInput = -6, kSeekError = -7, kInternalError = -8,
              kUnsupportedFormat = -9;

// <android/bitmap.h>
constexpr std::int32_t kFormatNone = 0, kFormatRgba8888 = 1, kFormatRgb565 = 4,
                       kFormatA8 = 8, kFormatF16 = 9, kFormat1010102 = 10;
constexpr std::int32_t kAlphaPremul = 0, kAlphaOpaque = 1;

// <android/data_space.h>: a standard (the primaries), a transfer and a range.
constexpr std::int32_t kStandardMask = 63 << 16, kStandard709 = 1 << 16,
                       kStandard2020 = 6 << 16, kStandard2020Cl = 7 << 16,
                       kStandardP3 = 10 << 16, kStandardAdobe = 11 << 16;
constexpr std::int32_t kTransferMask = 31 << 22, kTransferLinear = 1 << 22,
                       kTransferSrgb = 2 << 22, kTransfer170m = 3 << 22,
                       kTransfer22 = 4 << 22, kTransfer26 = 5 << 22,
                       kTransfer28 = 6 << 22, kTransferPq = 7 << 22;
constexpr std::int32_t kRangeFull = 1 << 27, kRangeExtended = 3 << 27;

int error_of(SkCodec::Result r) {
  switch (r) {
    case SkCodec::kSuccess:
      return kSuccess;
    case SkCodec::kIncompleteInput:
      return kIncomplete;
    case SkCodec::kErrorInInput:
      return kError;
    case SkCodec::kInvalidConversion:
      return kInvalidConversion;
    case SkCodec::kInvalidScale:
      return kInvalidScale;
    case SkCodec::kInvalidParameters:
      return kBadParameter;
    case SkCodec::kInvalidInput:
      return kInvalidInput;
    case SkCodec::kCouldNotRewind:
      return kSeekError;
    case SkCodec::kInternalError:
      return kInternalError;
    case SkCodec::kUnimplemented:
      return kUnsupportedFormat;
  }
  return kInternalError;
}

const char* mime_of(SkEncodedImageFormat f) {
  switch (f) {
    case SkEncodedImageFormat::kBMP:
      return "image/bmp";
    case SkEncodedImageFormat::kGIF:
      return "image/gif";
    case SkEncodedImageFormat::kICO:
      return "image/x-ico";
    case SkEncodedImageFormat::kJPEG:
      return "image/jpeg";
    case SkEncodedImageFormat::kPNG:
      return "image/png";
    case SkEncodedImageFormat::kWEBP:
      return "image/webp";
    case SkEncodedImageFormat::kWBMP:
      return "image/vnd.wap.wbmp";
    case SkEncodedImageFormat::kDNG:
      return "image/x-adobe-dng";
    case SkEncodedImageFormat::kHEIF:
      return "image/heif";
    case SkEncodedImageFormat::kAVIF:
      return "image/avif";
    default:
      return "";
  }
}

sk_sp<SkColorSpace> color_space_of(std::int32_t data_space) {
  skcms_Matrix3x3 gamut;
  switch (data_space & kStandardMask) {
    case kStandard709:
      gamut = SkNamedGamut::kSRGB;
      break;
    case kStandard2020:
    case kStandard2020Cl:
      gamut = SkNamedGamut::kRec2020;
      break;
    case kStandardP3:
      gamut = SkNamedGamut::kDisplayP3;
      break;
    case kStandardAdobe:
      gamut = SkNamedGamut::kAdobeRGB;
      break;
    default:
      return nullptr;
  }
  const auto gamma = [](float g) {
    return skcms_TransferFunction{g, 1, 0, 0, 0, 0, 0};
  };
  switch (data_space & kTransferMask) {
    case kTransferLinear:
      return SkColorSpace::MakeRGB(SkNamedTransferFn::kLinear, gamut);
    case kTransferSrgb:
      return SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB, gamut);
    case kTransfer170m:
      return SkColorSpace::MakeRGB(SkNamedTransferFn::kRec2020, gamut);
    case kTransfer22:
      return SkColorSpace::MakeRGB(gamma(2.2f), gamut);
    case kTransfer26:
      return SkColorSpace::MakeRGB(gamma(2.6f), gamut);
    case kTransfer28:
      return SkColorSpace::MakeRGB(gamma(2.8f), gamut);
    case kTransferPq:
      return SkColorSpace::MakeRGB(SkNamedTransferFn::kPQ, gamut);
    default:
      return nullptr;
  }
}

// The data space of a picture's own color space, or 0 (unknown) for one that
// has no name there. Decoding then converts no colors.
std::int32_t data_space_of(const SkColorSpace* cs, bool f16) {
  if (cs == nullptr)
    return 0;
  const std::int32_t range = f16 ? kRangeExtended : kRangeFull;
  if (cs->isSRGB())
    return kStandard709 | kTransferSrgb | range;
  constexpr std::int32_t kNamed[] = {
      kStandard709 | kTransferLinear, kStandardP3 | kTransferSrgb,
      kStandardAdobe | kTransfer22,   kStandard2020 | kTransfer170m,
      kStandard2020 | kTransferPq,
  };
  for (const std::int32_t named : kNamed) {
    if (SkColorSpace::Equals(cs, color_space_of(named).get()))
      return named | (named == kNamed[0] ? range : kRangeFull);
  }
  return 0;
}

struct Codec {
  std::unique_ptr<SkAndroidCodec> codec;
  SkEncodedOrigin origin = kDefault_SkEncodedOrigin;
  bool swaps = false;  // the origin turns the picture on its side
  bool opaque = false;
  SkISize decode_size = {0, 0};  // what Skia decodes, as encoded
  SkISize target_size = {0, 0};  // what the app gets, upright, before a crop
  std::optional<SkIRect> crop;
  SkColorType color_type = kRGBA_8888_SkColorType;
  sk_sp<SkColorSpace> color_space;
  bool unpremul = false;
  SkAndroidCodec::AndroidOptions options;

  SkISize turned(SkISize s) const {
    return swaps ? SkISize{s.height(), s.width()} : s;
  }
  SkAlphaType alpha_type() const {
    return opaque     ? kOpaque_SkAlphaType
           : unpremul ? kUnpremul_SkAlphaType
                      : kPremul_SkAlphaType;
  }
  SkImageInfo info(SkISize size) const {
    // A gray picture stands for ALPHA_8, which has no colors to convert.
    return SkImageInfo::Make(
        size, color_type, alpha_type(),
        color_type == kGray_8_SkColorType ? nullptr : color_space);
  }
  SkImageInfo output() const { return info(crop ? crop->size() : target_size); }
};

Codec* codec_of(void* p) {
  return static_cast<Codec*>(p);
}

int codec_create(const void* data,
                 std::size_t size,
                 void** out,
                 acl_image_header* header) {
  SkCodec::Result result = SkCodec::kInternalError;
  std::unique_ptr<SkCodec> sk = SkCodec::MakeFromStream(
      std::make_unique<SkMemoryStream>(data, size, /*copyData=*/false),
      &result);
  if (sk == nullptr)
    return result == SkCodec::kSuccess ? kInternalError : error_of(result);
  auto c = std::make_unique<Codec>();
  c->codec = SkAndroidCodec::MakeFromCodec(std::move(sk));
  if (c->codec == nullptr)
    return kInternalError;
  c->origin = c->codec->codec()->getOrigin();
  c->swaps = SkEncodedOriginSwapsWidthHeight(c->origin);
  c->opaque = c->codec->getInfo().isOpaque();
  c->decode_size = c->codec->codec()->dimensions();
  c->target_size = c->turned(c->decode_size);
  const bool f16 = c->codec->computeOutputColorType(kN32_SkColorType) ==
                   kRGBA_F16_SkColorType;
  if (f16)
    c->color_type = kRGBA_F16_SkColorType;
  const skcms_ICCProfile* icc = c->codec->getICCProfile();
  // Null for a profile Skia has no color space for: no conversion.
  c->color_space =
      icc != nullptr ? SkColorSpace::Make(*icc) : SkColorSpace::MakeSRGB();

  header->width = c->target_size.width();
  header->height = c->target_size.height();
  header->format = f16 ? kFormatF16 : kFormatRgba8888;
  header->alpha_flags = c->opaque ? kAlphaOpaque : kAlphaPremul;
  header->data_space = data_space_of(c->color_space.get(), f16);
  header->mime_type = mime_of(c->codec->getEncodedFormat());
  *out = c.release();
  return kSuccess;
}

void codec_destroy(void* p) {
  delete codec_of(p);
}

int codec_set_format(void* p, std::int32_t format) {
  Codec* c = codec_of(p);
  switch (format) {
    case kFormatRgba8888:
      c->color_type = kRGBA_8888_SkColorType;
      return kSuccess;
    case kFormatRgb565:
      if (!c->opaque)
        return kInvalidConversion;
      c->color_type = kRGB_565_SkColorType;
      return kSuccess;
    case kFormatA8:
      if (c->codec->getInfo().colorType() != kGray_8_SkColorType)
        return kInvalidConversion;
      c->color_type = kGray_8_SkColorType;
      return kSuccess;
    case kFormatF16:
      c->color_type = kRGBA_F16_SkColorType;
      return kSuccess;
    case kFormat1010102:
      c->color_type = kRGBA_1010102_SkColorType;
      return kSuccess;
    default:
      return format < kFormatNone || format > kFormat1010102
                 ? kBadParameter
                 : kInvalidConversion;
  }
}

int codec_set_unpremultiplied(void* p, int required) {
  Codec* c = codec_of(p);
  // Colors that are not multiplied by their alpha cannot be blended to scale.
  if (required != 0 && !c->opaque &&
      c->turned(c->decode_size) != c->target_size)
    return kInvalidConversion;
  c->unpremul = required != 0;
  return kSuccess;
}

int codec_set_data_space(void* p, std::int32_t data_space) {
  sk_sp<SkColorSpace> cs = color_space_of(data_space);
  if (cs == nullptr)
    return kBadParameter;
  codec_of(p)->color_space = std::move(cs);
  return kSuccess;
}

int codec_set_target_size(void* p, std::int32_t width, std::int32_t height) {
  Codec* c = codec_of(p);
  if (width <= 0 || height <= 0)
    return kInvalidScale;
  const SkISize target{width, height};
  const SkImageInfo info = c->info(target);
  const std::size_t row = info.minRowBytes();
  const std::size_t bytes = row != 0 ? info.computeByteSize(row) : 0;
  if (bytes == 0 || bytes > static_cast<std::size_t>(
                                std::numeric_limits<std::int32_t>::max()))
    return kInvalidScale;
  if (c->crop && (c->crop->right() > width || c->crop->bottom() > height))
    return kInvalidScale;
  // The nearest size at or above it that the codec can decode to itself.
  SkISize decode = c->turned(target);
  const int sample = c->codec->computeSampleSize(&decode);
  if (c->unpremul && !c->opaque && c->turned(decode) != target)
    return kInvalidScale;
  c->target_size = target;
  c->decode_size = decode;
  c->options.fSampleSize = sample;
  return kSuccess;
}

int codec_set_crop(void* p,
                   std::int32_t left,
                   std::int32_t top,
                   std::int32_t right,
                   std::int32_t bottom) {
  Codec* c = codec_of(p);
  const SkIRect crop = SkIRect::MakeLTRB(left, top, right, bottom);
  if (crop == SkIRect::MakeEmpty()) {
    c->crop.reset();
    return kSuccess;
  }
  if (left < 0 || top < 0 || left >= right || top >= bottom ||
      right > c->target_size.width() || bottom > c->target_size.height())
    return kBadParameter;
  c->crop = crop;
  return kSuccess;
}

int codec_sampled_size(void* p,
                       int sample_size,
                       std::int32_t* width,
                       std::int32_t* height) {
  Codec* c = codec_of(p);
  const SkISize size = c->turned(c->codec->getSampledDimensions(sample_size));
  *width = size.width();
  *height = size.height();
  return kSuccess;
}

std::size_t codec_minimum_stride(void* p) {
  return codec_of(p)->output().minRowBytes();
}

int codec_decode(void* p, void* pixels, std::size_t stride, std::size_t size) {
  Codec* c = codec_of(p);
  const SkImageInfo out = c->output();
  const std::size_t need = out.computeByteSize(stride);
  if (SkImageInfo::ByteSizeOverflowed(need) || size < need ||
      !out.validRowBytes(stride))
    return kBadParameter;

  const SkImageInfo decoded = c->info(c->decode_size);
  const bool turn = c->origin != kDefault_SkEncodedOrigin;
  const bool scale = c->turned(c->decode_size) != c->target_size;
  if (!turn && !scale && !c->crop)
    return error_of(
        c->codec->getAndroidPixels(decoded, pixels, stride, &c->options));

  // Into a bitmap of its own, and from there turned, scaled and cropped.
  SkBitmap whole;
  if (!whole.tryAllocPixels(decoded))
    return kInternalError;
  whole.eraseColor(SK_ColorTRANSPARENT);
  const SkCodec::Result result = c->codec->getAndroidPixels(
      decoded, whole.getPixels(), whole.rowBytes(), &c->options);
  if (result != SkCodec::kSuccess && result != SkCodec::kIncompleteInput &&
      result != SkCodec::kErrorInInput)
    return error_of(result);

  SkMatrix m;
  if (c->crop)
    m.setTranslate(-c->crop->fLeft, -c->crop->fTop);
  if (turn)
    m.preConcat(SkEncodedOriginToMatrix(c->origin, c->target_size.width(),
                                        c->target_size.height()));
  const SkISize lying = c->turned(c->target_size);
  m.preScale(static_cast<float>(lying.width()) / c->decode_size.width(),
             static_cast<float>(lying.height()) / c->decode_size.height());
  SkBitmap target;
  if (!target.installPixels(out, pixels, stride))
    return kInternalError;
  SkCanvas canvas(target, SkCanvas::ColorBehavior::kLegacy);
  canvas.setMatrix(m);
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  whole.setImmutable();  // asImage() then makes no copy
  canvas.drawImage(whole.asImage(), 0, 0,
                   SkSamplingOptions(SkFilterMode::kLinear), &paint);
  return error_of(result);
}

constexpr acl_image_codec_ops kOps = {
    &codec_create,         &codec_destroy,
    &codec_set_format,     &codec_set_unpremultiplied,
    &codec_set_data_space, &codec_set_target_size,
    &codec_set_crop,       &codec_sampled_size,
    &codec_minimum_stride, &codec_decode,
};

}  // namespace

// Found by name by a4l once this library is loaded.
extern "C" const acl_image_codec_ops* acl_graphics_image_codec() {
  return &kOps;
}
