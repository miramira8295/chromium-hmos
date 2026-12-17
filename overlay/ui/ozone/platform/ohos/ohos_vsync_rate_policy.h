// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef UI_OZONE_PLATFORM_OHOS_OHOS_VSYNC_RATE_POLICY_H_
#define UI_OZONE_PLATFORM_OHOS_OHOS_VSYNC_RATE_POLICY_H_

#include <cstdint>

namespace ui {

inline constexpr int32_t kOhosVSyncMinFrameRate = 24;
inline constexpr int32_t kOhosVSyncMaxFrameRate = 120;
inline constexpr int64_t kOhosVSyncStepDownHoldUs = 1000000;

// Snaps continuous content cadence estimates to discrete HarmonyOS LTPO panel
// refresh tiers so live video frame-interval jitter (e.g. 26..33 fps) does not
// churn hardware VSync requests on every frame.
constexpr int32_t QuantizeOhosVSyncRateHz(double hz) {
  if (!(hz > 0.0))
    return kOhosVSyncMaxFrameRate;
  if (hz <= 24.5)
    return 24;
  if (hz <= 34.0)
    return 30;
  if (hz <= 66.0)
    return 60;
  if (hz <= 96.0)
    return 90;
  return 120;
}

// Applies step-ups (e.g. scroll boost to 120 Hz), initial assignment, and idle
// release (0 Hz) immediately, while holding step-downs across `hold_us` so brief
// cadence dips during live video or mixed UI+video rendering never oscillate
// between tiers.
class OhosVSyncRateStabilizer {
 public:
  explicit constexpr OhosVSyncRateStabilizer(
      int64_t hold_us = kOhosVSyncStepDownHoldUs)
      : hold_us_(hold_us > 0 ? hold_us : 0) {}

  constexpr int32_t ResolveTarget(int32_t requested_rate,
                                  int32_t applied_rate,
                                  int64_t now_us) {
    if (requested_rate <= 0) {
      Reset();
      return 0;
    }
    if (applied_rate <= 0 || requested_rate > applied_rate) {
      Reset();
      return requested_rate;
    }
    if (requested_rate == applied_rate) {
      Reset();
      return applied_rate;
    }
    if (!pending_) {
      pending_ = true;
      pending_since_us_ = now_us;
      pending_peak_rate_ = requested_rate;
      return applied_rate;
    }
    if (requested_rate > pending_peak_rate_)
      pending_peak_rate_ = requested_rate;
    if (now_us - pending_since_us_ >= hold_us_) {
      const int32_t commit = pending_peak_rate_;
      Reset();
      return commit;
    }
    return applied_rate;
  }

  constexpr void Reset() {
    pending_ = false;
    pending_since_us_ = 0;
    pending_peak_rate_ = 0;
  }

 private:
  int64_t hold_us_;
  bool pending_ = false;
  int64_t pending_since_us_ = 0;
  int32_t pending_peak_rate_ = 0;
};

}  // namespace ui

#endif  // UI_OZONE_PLATFORM_OHOS_OHOS_VSYNC_RATE_POLICY_H_
