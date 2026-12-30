// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <string>

#include "base/command_line.h"
#include "base/no_destructor.h"
#include "third_party/blink/public/resources/grit/blink_resources.h"
#include "third_party/blink/renderer/core/layout/layout_theme_default.h"
#include "third_party/blink/renderer/platform/data_resource_helper.h"
#include "third_party/blink/renderer/platform/web_test_support.h"
#include "third_party/blink/renderer/platform/wtf/text/string_builder.h"

namespace blink {
namespace {

bool IsOhosDesktopDevice() {
  const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  if (!cmd) {
    return false;
  }
  const std::string ui_family = cmd->GetSwitchValueASCII("ohos-ui-family");
  if (ui_family == "aura_pc" || ui_family == "desktop") {
    return true;
  }
  const std::string device_class =
      cmd->GetSwitchValueASCII("ohos-device-class");
  return device_class == "pc" || device_class == "2in1";
}

class LayoutThemeOhos : public LayoutThemeDefault {
 public:
  static scoped_refptr<LayoutTheme> Create() {
    return base::AdoptRef(new LayoutThemeOhos());
  }

  String ExtraDefaultStyleSheet() override {
    StringBuilder builder;
    builder.Append(LayoutThemeDefault::ExtraDefaultStyleSheet());
    builder.Append(
        UncompressResourceAsASCIIString(IDR_UASTYLE_THEME_CHROMIUM_LINUX_CSS));
    if (!IsOhosDesktopDevice()) {
      builder.Append(UncompressResourceAsASCIIString(
          IDR_UASTYLE_THEME_CHROMIUM_ANDROID_CSS));
    }
    return builder.ToString();
  }

  String ExtraFullscreenStyleSheet() override {
    if (!IsOhosDesktopDevice()) {
      return UncompressResourceAsASCIIString(
          IDR_UASTYLE_FULLSCREEN_ANDROID_CSS);
    }
    return LayoutThemeDefault::ExtraFullscreenStyleSheet();
  }

  void AdjustInnerSpinButtonStyle(
      ComputedStyleBuilder& builder) const override {
    // Hide desktop numeric up/down spin arrows on touch/mobile OHOS devices,
    // matching LayoutThemeMobile, while keeping them on PC/2in1 and web tests.
    if (IsOhosDesktopDevice() || WebTestSupport::IsRunningWebTest()) {
      LayoutThemeDefault::AdjustInnerSpinButtonStyle(builder);
    }
  }

  Color TapHighlightColor() const override {
    return kDefaultOhosTapHighlightColor;
  }

  Color PlatformActiveSelectionForegroundColor(
      mojom::blink::ColorScheme color_scheme) const override {
    if (IsOhosDesktopDevice()) {
      return LayoutThemeDefault::PlatformActiveSelectionForegroundColor(
          color_scheme);
    }
    return active_selection_foreground_color_;
  }

  Color PlatformActiveSelectionBackgroundColor(
      mojom::blink::ColorScheme color_scheme) const override {
    if (IsOhosDesktopDevice()) {
      return LayoutThemeDefault::PlatformActiveSelectionBackgroundColor(
          color_scheme);
    }
    return active_selection_background_color_;
  }

  Color PlatformInactiveSelectionForegroundColor(
      mojom::blink::ColorScheme color_scheme) const override {
    if (IsOhosDesktopDevice() || !has_custom_inactive_selection_colors_) {
      return LayoutThemeDefault::PlatformInactiveSelectionForegroundColor(
          color_scheme);
    }
    return inactive_selection_foreground_color_;
  }

  Color PlatformInactiveSelectionBackgroundColor(
      mojom::blink::ColorScheme color_scheme) const override {
    if (IsOhosDesktopDevice() || !has_custom_inactive_selection_colors_) {
      return LayoutThemeDefault::PlatformInactiveSelectionBackgroundColor(
          color_scheme);
    }
    return inactive_selection_background_color_;
  }

  void SetSelectionColors(Color active_background_color,
                          Color active_foreground_color,
                          Color inactive_background_color,
                          Color inactive_foreground_color) override {
    active_selection_background_color_ = active_background_color;
    active_selection_foreground_color_ = active_foreground_color;
    inactive_selection_background_color_ = inactive_background_color;
    inactive_selection_foreground_color_ = inactive_foreground_color;
    has_custom_inactive_selection_colors_ = true;
    LayoutThemeDefault::SetSelectionColors(
        active_background_color, active_foreground_color,
        inactive_background_color, inactive_foreground_color);
  }

 private:
  static constexpr Color kDefaultOhosTapHighlightColor =
      Color::FromRGBA32(0x6633b5e5);
  static constexpr Color kDefaultOhosActiveSelectionBackgroundColor =
      Color::FromRGBA32(0x6633b5e5);
  static constexpr Color kDefaultOhosActiveSelectionForegroundColor =
      Color::FromRGBA32(0xFF000000);

  Color active_selection_background_color_ =
      kDefaultOhosActiveSelectionBackgroundColor;
  Color active_selection_foreground_color_ =
      kDefaultOhosActiveSelectionForegroundColor;
  Color inactive_selection_background_color_ = Color::kTransparent;
  Color inactive_selection_foreground_color_ = Color::kTransparent;
  bool has_custom_inactive_selection_colors_ = false;
};

}  // namespace

LayoutTheme& LayoutTheme::NativeTheme() {
  static const base::NoDestructor<scoped_refptr<LayoutTheme>> layout_theme(
      LayoutThemeOhos::Create());
  return **layout_theme;
}

}  // namespace blink
