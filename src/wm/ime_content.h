// SPDX-License-Identifier: Apache-2.0
// Provenance: original; Android SDK docs (android.text.InputType);
// text-input-unstable-v3 protocol (freedesktop, MIT). No GPL-3.0 sources.
//
// What a text field takes, for the compositor's keyboard: Android's
// EditorInfo.inputType as the content hint and purpose of text-input-v3. A
// keyboard shows a number pad for a phone number, and learns nothing from a
// password.
#pragma once

#include <cstdint>

namespace acl::wm {

struct ImeContent {
  std::uint32_t hint;     // zwp_text_input_v3.content_hint
  std::uint32_t purpose;  // zwp_text_input_v3.content_purpose
};

constexpr ImeContent ime_content(std::uint32_t input_type) noexcept {
  // GTK's text fields send completion, and GNOME Shell's keyboard stays away
  // from one that sends no hint at all.
  constexpr std::uint32_t kCompletion = 0x1;
  constexpr std::uint32_t kSecret = 0x40 | 0x80;  // hidden_text, sensitive_data
  const std::uint32_t variation = input_type & 0xff0;
  switch (input_type & 0xf) {
    case 1:  // TYPE_CLASS_TEXT
      switch (variation) {
        case 0x10:  // URI
          return {kCompletion, 5};
        case 0x20:  // EMAIL_ADDRESS
        case 0xd0:  // WEB_EMAIL_ADDRESS
          return {kCompletion, 6};
        case 0x60:  // PERSON_NAME
          return {kCompletion, 7};
        case 0x80:  // PASSWORD
        case 0x90:  // VISIBLE_PASSWORD
        case 0xe0:  // WEB_PASSWORD
          return {kSecret, 8};
        default:
          return {kCompletion, 0};
      }
    case 2:                   // TYPE_CLASS_NUMBER
      if (variation == 0x10)  // PASSWORD
        return {kSecret, 9};
      // SIGNED or DECIMAL: more than digits.
      return {kCompletion, (input_type & 0x3000) != 0 ? 3u : 2u};
    case 3:  // TYPE_CLASS_PHONE
      return {kCompletion, 4};
    case 4:  // TYPE_CLASS_DATETIME
      return {kCompletion,
              variation == 0x10 ? 10u : (variation == 0x20 ? 11u : 12u)};
    default:  // TYPE_NULL, or no class
      return {kCompletion, 0};
  }
}

}  // namespace acl::wm
