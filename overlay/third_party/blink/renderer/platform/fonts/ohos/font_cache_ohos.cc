// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/platform/fonts/ohos/font_cache_ohos.h"

#include <atomic>
#include <string>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "skia/ext/font_utils.h"
#include "third_party/blink/renderer/platform/font_family_names.h"
#include "third_party/blink/renderer/platform/fonts/font_cache.h"
#include "third_party/blink/renderer/platform/fonts/font_description.h"
#include "third_party/blink/renderer/platform/fonts/font_platform_data.h"
#include "third_party/blink/renderer/platform/fonts/simple_font_data.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"

namespace blink {

namespace {

std::string DefaultFontFamilyName() {
  sk_sp<SkTypeface> typeface =
      skia::DefaultFontMgr()->legacyMakeTypeface(nullptr, SkFontStyle());
  if (typeface) {
    SkString family_name;
    typeface->getFamilyName(&family_name);
    if (!family_name.isEmpty()) {
      return std::string(family_name.c_str(), family_name.size());
    }
  }
  return font_family_names::kSans.Utf8();
}

struct SystemFontFamilyState {
  base::Lock lock;
  bool initialized = false;
  std::string family;
  std::atomic<uint64_t> generation{1};
};

SystemFontFamilyState& SharedSystemFontFamilyState() {
  static base::NoDestructor<SystemFontFamilyState> state;
  return *state;
}

std::pair<std::string, uint64_t> ReadSystemFontFamilySnapshot() {
  SystemFontFamilyState& state = SharedSystemFontFamilyState();
  base::AutoLock lock(state.lock);
  if (!state.initialized) {
    state.family = DefaultFontFamilyName();
    state.initialized = true;
  }
  return {state.family, state.generation.load(std::memory_order_acquire)};
}

}  // namespace

// static
const AtomicString& FontCache::SystemFontFamily() {
  thread_local uint64_t cached_generation = 0;
  thread_local base::NoDestructor<AtomicString> cached_family;
  SystemFontFamilyState& state = SharedSystemFontFamilyState();
  const uint64_t current = state.generation.load(std::memory_order_acquire);
  if (cached_generation != current || cached_family->empty()) {
    auto [family, snapshot_gen] = ReadSystemFontFamilySnapshot();
    *cached_family = ToAtomicString(SkString(family.data(), family.size()));
    if (cached_family->empty()) {
      *cached_family = font_family_names::kSans;
    }
    cached_generation = snapshot_gen;
  }
  return *cached_family;
}

// static
void FontCache::SetSystemFontFamily(const AtomicString& family_name) {
  if (family_name.empty()) {
    return;
  }
  SystemFontFamilyState& state = SharedSystemFontFamilyState();
  base::AutoLock lock(state.lock);
  state.family = family_name.Utf8();
  state.initialized = true;
  state.generation.fetch_add(1, std::memory_order_release);
}

void ReloadOhosThemeFontCache() {
  const std::string resolved = DefaultFontFamilyName();
  {
    SystemFontFamilyState& state = SharedSystemFontFamilyState();
    base::AutoLock lock(state.lock);
    state.family = resolved;
    state.initialized = true;
    state.generation.fetch_add(1, std::memory_order_release);
  }
  FontCache::Get().Invalidate();
}

const SimpleFontData* FontCache::PlatformFallbackFontForCharacter(
    const FontDescription& font_description,
    UChar32 character,
    const SimpleFontData*,
    FontFallbackPriority fallback_priority) {
  sk_sp<SkFontMgr> font_manager = skia::DefaultFontMgr();
  std::string family_name = font_description.Family().FamilyName().Utf8();
  Bcp47Vector locales =
      GetBcp47LocaleForRequest(font_description, fallback_priority);
  sk_sp<SkTypeface> typeface = font_manager->matchFamilyStyleCharacter(
      family_name.empty() ? nullptr : family_name.c_str(),
      font_description.SkiaFontStyle(), locales.data(), locales.size(),
      character);
  if (!typeface) {
    typeface = font_manager->matchFamilyStyleCharacter(
        nullptr, font_description.SkiaFontStyle(), locales.data(),
        locales.size(), character);
  }
  if (!typeface) {
    return GetLastResortFallbackFont(font_description);
  }

  SkString fallback_family_name;
  typeface->getFamilyName(&fallback_family_name);
  bool synthetic_bold = font_description.Weight() >= kBoldThreshold &&
                        !typeface->isBold() &&
                        font_description.SyntheticBoldAllowed();
  bool synthetic_italic = font_description.Style() > kNormalSlopeValue &&
                          !typeface->isItalic() &&
                          font_description.SyntheticItalicAllowed();

  const auto* platform_data = MakeGarbageCollected<FontPlatformData>(
      std::move(typeface), fallback_family_name.c_str(),
      font_description.EffectiveFontSize(), synthetic_bold, synthetic_italic,
      font_description.TextRendering(), ResolvedFontFeatures(),
      font_description.Orientation());
  return FontDataFromFontPlatformData(platform_data);
}

}  // namespace blink
