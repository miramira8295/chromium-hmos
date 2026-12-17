// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "ui/ozone/platform/ohos/ohos_buffer_color_policy.h"

int main() {
  using namespace ui;
  // Reject RGBA8, RGB-only, float16 and partially truncated EGL imports even
  // when the native parcel claims RGBA_1010102. Every channel matters.
  assert(IsOhosTenBitGlFramebuffer(10, 10, 10, 2));
  assert(!IsOhosTenBitGlFramebuffer(8, 8, 8, 8));
  assert(!IsOhosTenBitGlFramebuffer(10, 10, 10, 0));
  assert(!IsOhosTenBitGlFramebuffer(16, 16, 16, 16));
  assert(!IsOhosTenBitGlFramebuffer(8, 10, 10, 2));
  assert(!IsOhosTenBitGlFramebuffer(10, 8, 10, 2));
  assert(!IsOhosTenBitGlFramebuffer(10, 10, 8, 2));
  const OhosOutputColor hdr{OhosOutputMode::kHdr10, 203000, 1000000};
  const OhosOutputColor sdr10{OhosOutputMode::kSdr10};
  const OhosOutputColor sdr8;
  const OhosOutputColor p3{OhosOutputMode::kP3Sdr10};
  assert(ValidOhosOutputColor(p3));
  assert(!ValidOhosOutputColor({OhosOutputMode::kP3Sdr10, 203000, 203000}));
  assert(CanSwitchOhosPhoneOutputColor(sdr10, p3, false, true));
  assert(CanSwitchOhosPhoneOutputColor(p3, sdr10, false, true));
  assert(CanSwitchOhosPhoneOutputColor(hdr, p3, true, true));
  assert(CanSwitchOhosPhoneOutputColor(p3, hdr, true, true));
  assert(!CanSwitchOhosPhoneOutputColor(sdr10, p3, true, false));
  assert(!CanSwitchOhosPhoneOutputColor(p3, hdr, false, true));
  assert(!CanSwitchOhosPhoneOutputColor(sdr8, p3, true, true));
  // SDR/HDR transitions cannot create capabilities that were never probed,
  // upgrade an SDR8 fallback, or accept malformed luminance metadata.
  assert(CanSwitchOhosPhoneOutputColor(hdr, sdr10, true));
  assert(CanSwitchOhosPhoneOutputColor(sdr10, hdr, true));
  assert(!CanSwitchOhosPhoneOutputColor(sdr10, hdr, false));
  assert(!CanSwitchOhosPhoneOutputColor(sdr8, hdr, true));
  assert(!CanSwitchOhosPhoneOutputColor(hdr, sdr8, true));
  assert(!CanSwitchOhosPhoneOutputColor(hdr, hdr, true));
  assert(!CanSwitchOhosPhoneOutputColor(
      sdr10, {OhosOutputMode::kHdr10, 0, 1000000}, true));
  int metadata_calls = 0;
  // Model a device rejecting HDR metadata: both SDR formats must still work.
  auto reject_metadata = [&] { ++metadata_calls; return false; };
  for (auto color : {sdr8, sdr10, p3}) {
    assert(SetOhosBufferColorTags(color, [](bool pq) { return !pq; },
                                  reject_metadata));
    assert(metadata_calls == 0);
  }
  assert(!SetOhosBufferColorTags(hdr, [](bool pq) { return pq; },
                                 reject_metadata));
  assert(metadata_calls == 1);
  // A failed color-space tag must not be reported as successful SDR/HDR.
  assert(!SetOhosBufferColorTags(sdr8, [](bool) { return false; },
                                 reject_metadata));
  assert(metadata_calls == 1);
  assert(SetOhosBufferColorTags(hdr, [](bool pq) { return pq; },
                                [] { return true; }));

  OhosHdrBufferState state;
  int clean_calls = 0;
  auto clean = [&] { ++clean_calls; return true; };
  assert(state.Prepare(sdr10, true, clean));
  assert(state.Prepare(sdr8, true, clean));
  assert(clean_calls == 0);  // Failed SDR10 probe does not poison SDR8.
  assert(state.Prepare(hdr, true, clean));
  assert(state.dirty());  // Also covers a failed/partial HDR metadata write.
  assert(!state.Prepare(sdr8, false, clean));
  assert(clean_calls == 0 && state.dirty());  // In-flight lease cannot be cleaned.
  assert(!state.Prepare(sdr8, true, [] { return false; }));
  assert(state.dirty());  // Never relabel stale HDR as safe SDR after failure.
  assert(state.Prepare(sdr8, true, clean));
  assert(clean_calls == 1 && !state.dirty());
  for (int frame = 0; frame < 120; ++frame)
    assert(state.Prepare(sdr8, true, clean));
  assert(clean_calls == 1);  // No per-frame queue rebuild.
  assert(state.Prepare(hdr, true, clean));
  assert(state.Prepare(hdr, false, clean));
  assert(clean_calls == 1);  // Brightness changes keep HDR buffers.
  assert(state.Prepare(sdr10, true, clean));
  assert(clean_calls == 2 && !state.dirty());
  assert(state.Prepare(hdr, true, clean));
  assert(!state.Prepare(p3, false, clean));
  assert(state.Prepare(p3, true, clean));
  assert(clean_calls == 3 && !state.dirty());
  assert(state.Prepare(sdr10, true, clean));
  assert(clean_calls == 3);  // P3 itself never leaves HDR metadata behind.

  // Display filtering: ignore dead displays, mirror/none virtual screens, and
  // non-default virtual displays lacking color metadata (e.g. displayId=1138),
  // while keeping two real physical/extended displays in SDR mode.
  assert(!EvaluateOhosSingleDisplayColorSupport(nullptr, 0).supported);
  {
    const OhosDisplayColorCandidate single[] = {
        {0, true, true, true, OhosDisplaySourceMode::kMain, true},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(single, 1, 0);
    assert(m.supported && m.display_id == 0);
  }
  {
    const OhosDisplayColorCandidate unsupported[] = {
        {0, true, true, true, OhosDisplaySourceMode::kMain, false},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(unsupported, 1, 0);
    assert(!m.supported);
  }
  {
    // Phone display (id=0) + transient virtual display (id=1138, no color/HDR
    // metadata, or source_mode=kMirror / kNone).
    const OhosDisplayColorCandidate with_virtual[] = {
        {0, true, true, true, OhosDisplaySourceMode::kMain, true},
        {1138, true, true, false, OhosDisplaySourceMode::kUnknown, false},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(with_virtual, 2, 0);
    assert(m.supported && m.display_id == 0);
  }
  {
    // Mirror virtual display even if it carries color metadata must be ignored.
    const OhosDisplayColorCandidate with_mirror[] = {
        {0, true, true, true, OhosDisplaySourceMode::kMain, true},
        {1138, true, true, true, OhosDisplaySourceMode::kMirror, false},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(with_mirror, 2, 0);
    assert(m.supported && m.display_id == 0);
  }
  {
    // Dead second display must be ignored.
    const OhosDisplayColorCandidate with_dead[] = {
        {0, true, true, true, OhosDisplaySourceMode::kMain, true},
        {1, false, false, true, OhosDisplaySourceMode::kExtend, true},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(with_dead, 2, 0);
    assert(m.supported && m.display_id == 0);
  }
  {
    // Two active physical/extended displays stay SDR until per-window routing.
    const OhosDisplayColorCandidate dual_physical[] = {
        {0, true, true, true, OhosDisplaySourceMode::kMain, true},
        {2, true, true, true, OhosDisplaySourceMode::kExtend, true},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(dual_physical, 2, 0);
    assert(!m.supported);
  }
  {
    // Default display temporarily reports no metadata: do not advertise P3/HDR.
    const OhosDisplayColorCandidate empty_default[] = {
        {0, true, true, false, OhosDisplaySourceMode::kMain, false},
    };
    const auto m = EvaluateOhosSingleDisplayColorSupport(empty_default, 1, 0);
    assert(!m.supported);
  }
  puts("PASS phone SDR metadata fallback, HDR retirement and steady-state reuse");
}
