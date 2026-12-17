// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include <cassert>
#include <cstdio>
#include <limits>
#include "ui/ozone/platform/ohos/ohos_vsync_rate_policy.h"

int main() {
  using namespace ui;

  // Quantization tiers: 24, 30, 60, 90, 120.
  assert(QuantizeOhosVSyncRateHz(0.0) == 120);
  assert(QuantizeOhosVSyncRateHz(-10.0) == 120);
  assert(QuantizeOhosVSyncRateHz(std::numeric_limits<double>::quiet_NaN()) ==
         120);
  assert(QuantizeOhosVSyncRateHz(12.0) == 24);
  assert(QuantizeOhosVSyncRateHz(23.976) == 24);
  assert(QuantizeOhosVSyncRateHz(24.0) == 24);
  assert(QuantizeOhosVSyncRateHz(24.5) == 24);
  assert(QuantizeOhosVSyncRateHz(25.0) == 30);
  assert(QuantizeOhosVSyncRateHz(27.0) == 30);
  assert(QuantizeOhosVSyncRateHz(29.97) == 30);
  assert(QuantizeOhosVSyncRateHz(30.0) == 30);
  assert(QuantizeOhosVSyncRateHz(32.0) == 30);
  assert(QuantizeOhosVSyncRateHz(34.0) == 30);
  assert(QuantizeOhosVSyncRateHz(35.0) == 60);
  assert(QuantizeOhosVSyncRateHz(48.0) == 60);
  assert(QuantizeOhosVSyncRateHz(59.94) == 60);
  assert(QuantizeOhosVSyncRateHz(60.0) == 60);
  assert(QuantizeOhosVSyncRateHz(64.0) == 60);
  assert(QuantizeOhosVSyncRateHz(66.0) == 60);
  assert(QuantizeOhosVSyncRateHz(67.0) == 90);
  assert(QuantizeOhosVSyncRateHz(90.0) == 90);
  assert(QuantizeOhosVSyncRateHz(96.0) == 90);
  assert(QuantizeOhosVSyncRateHz(97.0) == 120);
  assert(QuantizeOhosVSyncRateHz(120.0) == 120);
  assert(QuantizeOhosVSyncRateHz(144.0) == 120);

  // Hysteresis + step-down hold stabilizer.
  OhosVSyncRateStabilizer stabilizer(1000000);  // 1.0 s hold.
  // Initial assignment (applied = -1) is immediate.
  assert(stabilizer.ResolveTarget(120, -1, 100000) == 120);
  // Stepping down from 120 -> 30 waits 1.0 s.
  assert(stabilizer.ResolveTarget(30, 120, 200000) == 120);
  assert(stabilizer.ResolveTarget(30, 120, 800000) == 120);
  assert(stabilizer.ResolveTarget(30, 120, 1199999) == 120);
  assert(stabilizer.ResolveTarget(30, 120, 1200000) == 30);

  // While at 30 Hz, momentary boost up to 60 Hz is immediate (0 ms delay).
  assert(stabilizer.ResolveTarget(60, 30, 1300000) == 60);
  // Dropping back to 24 then bouncing to 60 cancels step-down and stays at 60.
  assert(stabilizer.ResolveTarget(24, 60, 1400000) == 60);
  assert(stabilizer.ResolveTarget(60, 60, 1600000) == 60);

  // Steady drop 60 -> 24, briefly poking 30 during the hold, commits the peak (30).
  assert(stabilizer.ResolveTarget(24, 60, 2000000) == 60);
  assert(stabilizer.ResolveTarget(30, 60, 2300000) == 60);
  assert(stabilizer.ResolveTarget(24, 60, 2600000) == 60);
  assert(stabilizer.ResolveTarget(24, 60, 3000000) == 30);

  // Instant boost up to 120 Hz on scroll/touch while at 30 Hz.
  assert(stabilizer.ResolveTarget(120, 30, 3100000) == 120);

  // Idle release (0 Hz) is immediate, and wake-from-idle (0 -> 30) is immediate.
  assert(stabilizer.ResolveTarget(0, 120, 3200000) == 0);
  assert(stabilizer.ResolveTarget(30, 0, 3300000) == 30);

  puts("PASS VSync rate quantization and step-down stabilization");
}
