// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef UI_OZONE_PLATFORM_OHOS_OHOS_BUFFER_COLOR_POLICY_H_
#define UI_OZONE_PLATFORM_OHOS_OHOS_BUFFER_COLOR_POLICY_H_
#include <cstddef>
#include <cstdint>
#include <optional>
#include "ui/ozone/platform/ohos/ohos_output_color.h"

namespace ui {
enum class OhosDisplaySourceMode : int {
  kUnknown = -1,
  kNone = 0,
  kMain = 1,
  kMirror = 2,
  kExtend = 3,
  kAlone = 4,
};

struct OhosDisplayColorCandidate {
  uint64_t id = 0;
  bool is_alive = true;
  bool is_powered_on = true;
  bool has_color_metadata = false;
  OhosDisplaySourceMode source_mode = OhosDisplaySourceMode::kUnknown;
  bool supports_target = false;
};

struct OhosSingleDisplayMatch {
  bool supported = false;
  uint64_t display_id = 0;
};

// Filters out dead displays, mirror/none virtual outputs, and non-default
// virtual screens lacking physical color/HDR metadata so transient virtual
// displays (e.g. CastEngine/Anco displayId=1138) do not break single-display
// P3/HDR probing while multiple real physical displays still stay SDR.
constexpr OhosSingleDisplayMatch EvaluateOhosSingleDisplayColorSupport(
    const OhosDisplayColorCandidate* displays,
    size_t count,
    std::optional<uint64_t> default_display_id = std::nullopt) {
  if (!displays || count == 0)
    return {};
  size_t relevant_count = 0;
  OhosDisplayColorCandidate matched{};
  for (size_t i = 0; i < count; ++i) {
    const auto& d = displays[i];
    if (!d.is_alive)
      continue;
    if (d.source_mode == OhosDisplaySourceMode::kNone ||
        d.source_mode == OhosDisplaySourceMode::kMirror)
      continue;
    const bool is_default =
        default_display_id.has_value() ? (d.id == *default_display_id)
                                       : (d.id == 0);
    if (!d.has_color_metadata && !is_default)
      continue;
    ++relevant_count;
    matched = d;
  }
  if (relevant_count == 1)
    return {matched.supports_target, matched.id};
  return {};
}

// NativeBuffer consumes an unsigned byte for the metadata type. NONE (-1)
// cannot be represented by that setter on affected systems. SDR needs only its
// color space; reuse of former HDR buffers is handled by the queue policy
// below.
template <typename SetSpace, typename SetHdr>
bool SetOhosBufferColorTags(const OhosOutputColor& color,
                            SetSpace set_space,
                            SetHdr set_hdr) {
  if (!ValidOhosOutputColor(color))
    return false;
  const bool hdr = color.mode == OhosOutputMode::kHdr10;
  return set_space(hdr) && (!hdr || set_hdr());
}

class OhosHdrBufferState {
 public:
  template <typename Clean>
  bool Prepare(const OhosOutputColor& color, bool idle, Clean clean) {
    if (color.mode == OhosOutputMode::kHdr10) {
      // Include failed/partial HDR tagging. Mark before touching the buffer.
      dirty_ = true;
      return true;
    }
    if (!dirty_)
      return true;
    if (!idle || !clean())
      return false;
    dirty_ = false;
    return true;
  }
  bool dirty() const { return dirty_; }

 private:
  bool dirty_ = false;
};
}  // namespace ui
#endif
