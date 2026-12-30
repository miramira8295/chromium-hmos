// Copyright (c) 2026
// Licensed under the Apache License, Version 2.0.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/bind.h"
#include "base/test/task_environment.h"
#include "chrome/browser/ui/navigator/browser_navigator_params_utils.h"
#include "chrome/browser/ui/views/chrome_views_delegate_ohos_utils.h"
#include "ohos_nweb/src/aura_shell/ohos_aura_input_router.h"
#include "ohos_nweb/src/aura_shell/ohos_aura_shell_host.h"
#include "ohos_nweb/src/aura_shell/ohos_aura_xcomponent_bridge.h"
#include "ohos_nweb/src/aura_shell/ohos_chrome_main_runner.h"
#include "ui/base/resource/ohos_product_branding.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/pointer_details.h"
#include "ui/ozone/platform/ohos/ohos_event_source.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"
#include "ui/ozone/platform/ohos/ohos_screen.h"

namespace ohos_nweb {
namespace {

bool ContainsArgument(const std::vector<std::string>& arguments,
                      const std::string& expected) {
  return std::ranges::find(arguments, expected) != arguments.end();
}

TEST(NWebAuraShellTest, LocalizedProductBrandingPreservesProtocolAndPlatform) {
  EXPECT_EQ(u"About Chromium", ui::ApplyOhosProductBranding(u"About Chromium"));
  EXPECT_EQ(u"Chromium settings: chrome://settings on ChromeOS",
            ui::ApplyOhosProductBranding(
                u"Google Chrome settings: chrome://settings on ChromeOS"));
}

TEST(NWebAuraShellTest, XComponentStateFollowsLifecycle) {
  OhosAuraXComponentBridge bridge;

  bridge.OnSurfaceCreated();
  bridge.OnVisibilityChanged(true);
  bridge.OnFocusChanged(true);
  bridge.OnSurfaceChanged(1.0, 2.0, 800.0, 600.0, 2.0);

  EXPECT_TRUE(bridge.state().created);
  EXPECT_TRUE(bridge.state().visible);
  EXPECT_TRUE(bridge.state().focused);
  EXPECT_EQ(800.0, bridge.state().width);
  EXPECT_EQ(600.0, bridge.state().height);
  EXPECT_EQ(2.0, bridge.state().density);

  bridge.OnSurfaceDestroyed();
  EXPECT_FALSE(bridge.state().created);
}

TEST(NWebAuraShellTest, KeyEventsOnlyConsumeWhenFocused) {
  OhosAuraInputRouter router;

  EXPECT_FALSE(router.DispatchKeyEvent("{}"));
  EXPECT_FALSE(router.focused_for_testing());
  router.SetFocused(true);
  EXPECT_FALSE(router.DispatchKeyEvent("{}"));
}

TEST(NWebAuraShellTest, ValidKeyEventRestoresRouterFocus) {
  OhosAuraInputRouter router;

  router.SetFocused(false);
  EXPECT_FALSE(
      router.DispatchKeyEvent(R"({"action":0,"keyCode":2017,"keyText":"a"})"));
  EXPECT_TRUE(router.focused_for_testing());
}

TEST(NWebAuraShellTest, PointerPressRestoresInputFocus) {
  OhosAuraInputRouter router;

  router.SetFocused(false);
  router.DispatchPointerEvent(
      R"({"action":2,"pointerType":"mouse","x":10,"y":20})");
  EXPECT_FALSE(router.focused_for_testing());

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","x":10,"y":20})");
  EXPECT_TRUE(router.focused_for_testing());
}

TEST(NWebAuraShellTest, AbsoluteNativeMouseRootIsNotOffsetByWindowOrigin) {
  constexpr char kComponentId[] = "aura_shell_pointer_density_test";
  void* native_window = reinterpret_cast<void*>(0x1234);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(640, 320, 1600, 1200), 2.0f);

  OhosAuraInputRouter router;
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","button":0,"x":200,"y":100,"rootX":840,"rootY":420,"physicalPixels":true})");

  EXPECT_DOUBLE_EQ(200.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(100.0, router.last_pointer_y_for_testing());
  EXPECT_DOUBLE_EQ(840.0, router.last_pointer_root_x_for_testing());
  EXPECT_DOUBLE_EQ(420.0, router.last_pointer_root_y_for_testing());
  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, AbsoluteNativeTouchRootIsNotOffsetByWindowOrigin) {
  constexpr char kComponentId[] = "aura_shell_pointer_touch_root_test";
  void* native_window = reinterpret_cast<void*>(0x1234);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(640, 320, 1600, 1200), 2.0f);

  OhosAuraInputRouter router;
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"touch","button":0,"x":200,"y":100,"rootX":840,"rootY":420,"rootWindowRelative":false,"physicalPixels":true})");

  EXPECT_DOUBLE_EQ(200.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(100.0, router.last_pointer_y_for_testing());
  EXPECT_DOUBLE_EQ(840.0, router.last_pointer_root_x_for_testing());
  EXPECT_DOUBLE_EQ(420.0, router.last_pointer_root_y_for_testing());
  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, NativeTouchPreservesPlatformTimestamp) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  OhosAuraInputRouter router;
  const base::TimeTicks expected =
      base::TimeTicks::Now() - base::Milliseconds(5);
  const int64_t kTimestampNs = expected.since_origin().InNanoseconds();

  router.DispatchNativeTouchEvent({.action = 0,
                                   .pointer_id = 7,
                                   .x = 20.0f,
                                   .y = 30.0f,
                                   .root_x = 120.0f,
                                   .root_y = 230.0f,
                                   .timestamp_ns = kTimestampNs});

  EXPECT_EQ(expected, router.last_touch_timestamp_for_testing());
  EXPECT_DOUBLE_EQ(20.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(30.0, router.last_pointer_y_for_testing());
  EXPECT_DOUBLE_EQ(120.0, router.last_pointer_root_x_for_testing());
  EXPECT_DOUBLE_EQ(230.0, router.last_pointer_root_y_for_testing());
}

TEST(NWebAuraShellTest, ClockSkewTouchTimestampRebasesWhilePreservingDeltas) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  OhosAuraInputRouter router;
  // Simulate a timestamp shifted 1 hour ahead of CLOCK_MONOTONIC (e.g. from
  // CLOCK_BOOTTIME after deep suspend).
  const int64_t base_ns =
      (base::TimeTicks::Now() + base::Hours(1)).since_origin().InNanoseconds();

  router.DispatchNativeTouchEvent({.action = 0,
                                   .pointer_id = 1,
                                   .x = 10.0f,
                                   .y = 10.0f,
                                   .timestamp_ns = base_ns});
  const base::TimeTicks t0 = router.last_touch_timestamp_for_testing();
  const base::TimeTicks now_after_first = base::TimeTicks::Now();
  EXPECT_LE((t0 - now_after_first).magnitude(), base::Seconds(2));

  router.DispatchNativeTouchEvent({.action = 2,
                                   .pointer_id = 1,
                                   .x = 15.0f,
                                   .y = 20.0f,
                                   .timestamp_ns = base_ns + 4000000});
  const base::TimeTicks t1 = router.last_touch_timestamp_for_testing();
  EXPECT_EQ(base::Milliseconds(4), t1 - t0);
}

TEST(NWebAuraShellTest, MetaModifierClearsOnReleaseWithOsModifierStates) {
  OhosAuraInputRouter router;

  // ARKUI_KEYCODE_META_LEFT = 2076, ARKUI_KEY_EVENT_DOWN = 0, UP = 1.
  router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2076,"keyText":"","dispatchSource":"native","modifierStates":0})");
  EXPECT_NE(0, router.event_flags_for_testing() & ui::EF_COMMAND_DOWN);

  router.DispatchKeyEvent(
      R"({"action":1,"keyCode":2076,"keyText":"","dispatchSource":"native","modifierStates":0})");
  EXPECT_EQ(0, router.event_flags_for_testing() & ui::EF_COMMAND_DOWN);
}

TEST(NWebAuraShellTest, MultiTouchAndHistoricalMovesPreserveOrder) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  const auto make_touch = [](ui::EventType type, int pointer_id, float y) {
    return std::make_unique<ui::TouchEvent>(
        type, gfx::PointF(10.0f, y), gfx::PointF(10.0f, y),
        base::TimeTicks::Now(),
        ui::PointerDetails(ui::EventPointerType::kTouch, pointer_id));
  };

  // Historical samples (allow_coalesce = false) must not coalesce away.
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 1, 10.0f),
      gfx::kNullAcceleratedWidget, /*allow_coalesce=*/false));
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 1, 20.0f),
      gfx::kNullAcceleratedWidget, /*allow_coalesce=*/false));
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 1, 30.0f)));
  auto stats = ui::OhosEventSource::GetTouchMoveQueueStatsForTesting();
  EXPECT_EQ(3u, stats.received);
  EXPECT_EQ(0u, stats.coalesced);
  EXPECT_EQ(3u, stats.pending);

  // Another finger's discrete UP must close finger 1's coalescing window so a
  // subsequent finger 1 MOVE cannot jump ahead of finger 2's UP.
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchReleased, 2, 30.0f)));
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 1, 40.0f)));
  stats = ui::OhosEventSource::GetTouchMoveQueueStatsForTesting();
  EXPECT_EQ(4u, stats.received);
  EXPECT_EQ(0u, stats.coalesced);
  EXPECT_EQ(4u, stats.pending);

  task_environment.RunUntilIdle();
  stats = ui::OhosEventSource::GetTouchMoveQueueStatsForTesting();
  EXPECT_EQ(4u, stats.dispatched);
  EXPECT_EQ(0u, stats.pending);
}

TEST(NWebAuraShellTest, TouchRadiusScalesWithDensityAndStylusDefaults) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  constexpr char kComponentId[] = "aura_shell_touch_radius_density_test";
  void* native_window = reinterpret_cast<void*>(0x2468);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(0, 0, 1316, 2832), 3.25f);

  OhosAuraInputRouter router(kComponentId);
  // Finger contact gets 10 dip * 3.25 = 32.5 physical px radius.
  router.DispatchNativeTouchEvent(
      {.action = 0, .pointer_id = 1, .x = 100.0f, .y = 200.0f, .tool_type = 1});
  EXPECT_FLOAT_EQ(32.5f, router.last_touch_radius_x_for_testing());
  EXPECT_FLOAT_EQ(1.0f, router.last_touch_force_for_testing());
  EXPECT_EQ(static_cast<int>(ui::EventPointerType::kTouch),
            router.last_touch_pointer_type_for_testing());

  // Brush (4) and Airbrush (6) map to kPen, use fine stylus radius (1 dip *
  // density) and W3C 0.5 default force when pressure is unreported.
  router.DispatchNativeTouchEvent(
      {.action = 0, .pointer_id = 2, .x = 100.0f, .y = 200.0f, .tool_type = 4});
  EXPECT_FLOAT_EQ(3.25f, router.last_touch_radius_x_for_testing());
  EXPECT_FLOAT_EQ(0.5f, router.last_touch_force_for_testing());
  EXPECT_EQ(static_cast<int>(ui::EventPointerType::kPen),
            router.last_touch_pointer_type_for_testing());

  router.DispatchNativeTouchEvent({.action = 2,
                                   .pointer_id = 2,
                                   .x = 110.0f,
                                   .y = 210.0f,
                                   .tool_type = 6,
                                   .force = 0.75f});
  EXPECT_FLOAT_EQ(0.75f, router.last_touch_force_for_testing());
  EXPECT_EQ(static_cast<int>(ui::EventPointerType::kPen),
            router.last_touch_pointer_type_for_testing());

  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, TouchMovesCoalesceWithoutCrossingDiscreteEvents) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  const auto make_touch = [](ui::EventType type, float y) {
    return std::make_unique<ui::TouchEvent>(
        type, gfx::PointF(10.0f, y), gfx::PointF(10.0f, y),
        base::TimeTicks::Now(),
        ui::PointerDetails(ui::EventPointerType::kTouch, 9));
  };

  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 10.0f)));
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 20.0f)));
  auto stats = ui::OhosEventSource::GetTouchMoveQueueStatsForTesting();
  EXPECT_EQ(2u, stats.received);
  EXPECT_EQ(1u, stats.coalesced);
  EXPECT_EQ(1u, stats.pending);

  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchReleased, 20.0f)));
  EXPECT_TRUE(ui::OhosEventSource::PostEvent(
      make_touch(ui::EventType::kTouchMoved, 30.0f)));
  stats = ui::OhosEventSource::GetTouchMoveQueueStatsForTesting();
  EXPECT_EQ(3u, stats.received);
  EXPECT_EQ(1u, stats.coalesced);
  EXPECT_EQ(2u, stats.pending);

  task_environment.RunUntilIdle();
  stats = ui::OhosEventSource::GetTouchMoveQueueStatsForTesting();
  EXPECT_EQ(2u, stats.dispatched);
  EXPECT_EQ(0u, stats.pending);
}

TEST(NWebAuraShellTest, LegacyWindowRelativeRootIncludesWindowOrigin) {
  constexpr char kComponentId[] = "aura_shell_pointer_root_test";
  void* native_window = reinterpret_cast<void*>(0x1234);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(640, 320, 1600, 1200), 2.0f);

  OhosAuraInputRouter router;
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"touch","button":0,"x":200,"y":100,"rootX":200,"rootY":160,"rootWindowRelative":true,"physicalPixels":true})");

  EXPECT_DOUBLE_EQ(840.0, router.last_pointer_root_x_for_testing());
  EXPECT_DOUBLE_EQ(480.0, router.last_pointer_root_y_for_testing());
  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, LogicalPointerCoordinatesExpandToPhysicalPixels) {
  constexpr char kComponentId[] = "aura_shell_pointer_density_test";
  void* native_window = reinterpret_cast<void*>(0x1234);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(640, 320, 1600, 1200), 2.0f);

  OhosAuraInputRouter router;
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","button":0,"x":100,"y":50})");

  EXPECT_DOUBLE_EQ(200.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(100.0, router.last_pointer_y_for_testing());
  EXPECT_DOUBLE_EQ(840.0, router.last_pointer_root_x_for_testing());
  EXPECT_DOUBLE_EQ(420.0, router.last_pointer_root_y_for_testing());
  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, LosingFocusClearsPointerAndModifierState) {
  OhosAuraInputRouter router;

  router.SetFocused(true);
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","button":0,"x":10,"y":20})");
  EXPECT_NE(0, router.mouse_button_flags_for_testing());

  router.SetFocused(false);
  EXPECT_FALSE(router.focused_for_testing());
  EXPECT_EQ(0, router.event_flags_for_testing());
  EXPECT_EQ(0, router.mouse_button_flags_for_testing());
}

TEST(NWebAuraShellTest, MouseCancelClearsPointerState) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","button":0,"x":10,"y":20})");
  EXPECT_NE(0, router.mouse_button_flags_for_testing());

  router.DispatchPointerEvent(
      R"({"action":13,"pointerType":"mouse","button":0,"x":10,"y":20})");
  EXPECT_EQ(0, router.mouse_button_flags_for_testing());
}

TEST(NWebAuraShellTest, DuplicateMouseButtonsAreSuppressedAcrossSources) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"arkui","button":0,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"arkui","button":0,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":12,"y":18})");
  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"native","button":0,"x":12,"y":18})");
  EXPECT_EQ(2, router.suppressed_pointer_events_for_testing());
}

TEST(NWebAuraShellTest, MouseReleaseWithoutButtonClearsPressedState) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  EXPECT_NE(0, router.mouse_button_flags_for_testing());

  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"native","button":-1,"x":10,"y":20})");
  EXPECT_EQ(0, router.mouse_button_flags_for_testing());
}

TEST(NWebAuraShellTest, NewPressRecoversMissedMouseRelease) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  EXPECT_NE(0, router.mouse_button_flags_for_testing());

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":12,"y":22})");
  EXPECT_EQ(ui::EF_LEFT_MOUSE_BUTTON, router.mouse_button_flags_for_testing());
  EXPECT_EQ(ui::EF_LEFT_MOUSE_BUTTON,
            router.last_mouse_changed_button_flags_for_testing());
}

TEST(NWebAuraShellTest, MouseReleaseRetainsChangedButtonInEventFlags) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  EXPECT_EQ(ui::EF_LEFT_MOUSE_BUTTON,
            router.last_mouse_event_flags_for_testing());
  EXPECT_EQ(ui::EF_LEFT_MOUSE_BUTTON,
            router.last_mouse_changed_button_flags_for_testing());

  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  EXPECT_EQ(0, router.mouse_button_flags_for_testing());
  EXPECT_EQ(ui::EF_LEFT_MOUSE_BUTTON,
            router.last_mouse_event_flags_for_testing());
  EXPECT_EQ(ui::EF_LEFT_MOUSE_BUTTON,
            router.last_mouse_changed_button_flags_for_testing());
}

TEST(NWebAuraShellTest, MouseReleaseDedupTreatsMissingButtonAsSameButton) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"arkui","button":0,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"native","button":-1,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"arkui","button":0,"x":10,"y":20})");

  EXPECT_EQ(0, router.mouse_button_flags_for_testing());
  EXPECT_EQ(2, router.suppressed_pointer_events_for_testing());
}

TEST(NWebAuraShellTest, BatchedDoubleClickPreservesOneCopyOfEachEvent) {
  OhosAuraInputRouter router;

  for (int click = 0; click < 2; ++click) {
    router.DispatchPointerEvent(
        R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
    router.DispatchPointerEvent(
        R"({"action":1,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  }
  EXPECT_EQ(0, router.suppressed_pointer_events_for_testing());

  for (int click = 0; click < 2; ++click) {
    router.DispatchPointerEvent(
        R"({"action":0,"pointerType":"mouse","dispatchSource":"arkui","button":0,"x":10,"y":20})");
    router.DispatchPointerEvent(
        R"({"action":1,"pointerType":"mouse","dispatchSource":"arkui","button":0,"x":10,"y":20})");
  }
  EXPECT_EQ(4, router.suppressed_pointer_events_for_testing());
}

TEST(NWebAuraShellTest, SeparateClicksFromOneSourceAreNotSuppressed) {
  OhosAuraInputRouter router;

  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":1,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","button":0,"x":10,"y":20})");

  EXPECT_EQ(0, router.suppressed_pointer_events_for_testing());
}

TEST(NWebAuraShellTest, DuplicateKeysAreSuppressedAcrossSources) {
  OhosAuraInputRouter router;

  EXPECT_FALSE(router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2017,"keyText":"a","dispatchSource":"arkui"})"));
  EXPECT_FALSE(router.DispatchKeyEvent(
      R"({"action":1,"keyCode":2017,"keyText":"a","dispatchSource":"arkui"})"));
  EXPECT_TRUE(router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2017,"keyText":"","dispatchSource":"native"})"));
  EXPECT_TRUE(router.DispatchKeyEvent(
      R"({"action":1,"keyCode":2017,"keyText":"","dispatchSource":"native"})"));
  EXPECT_EQ(2, router.suppressed_key_events_for_testing());
}

TEST(NWebAuraShellTest, SecondaryViewsWidgetsShareTheXComponentCompositor) {
  const gfx::NativeView owner =
      reinterpret_cast<gfx::NativeView>(static_cast<uintptr_t>(1));
  for (const views::Widget::InitParams::Type type :
       {views::Widget::InitParams::TYPE_MENU,
        views::Widget::InitParams::TYPE_TOOLTIP,
        views::Widget::InitParams::TYPE_BUBBLE,
        views::Widget::InitParams::TYPE_POPUP}) {
    views::Widget::InitParams params(
        views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET, type);
    params.parent = owner;
    EXPECT_TRUE(chrome::ohos::ShouldEmbedSecondaryWidget(params));
  }

  views::Widget::InitParams root(
      views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW);
  EXPECT_FALSE(chrome::ohos::ShouldEmbedSecondaryWidget(root));
  root.context = owner;
  EXPECT_TRUE(chrome::ohos::ShouldEmbedSecondaryWidget(root));
}

TEST(NWebAuraShellTest, ChromiumArgumentsPlaceTheGpuProcess) {
  AuraStartupConfig config;
  config.device_class = "tablet";
  OhosChromeMainRunner runner;
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--in-process-gpu"));

  config.gpu_process = "separate";
  EXPECT_FALSE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                                "--in-process-gpu"));

  // Skia on Vulkan goes with a GPU process of its own.
  config.skia_backend = "vulkan";
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--use-vulkan=native"));

  // A phone cannot start native children, so the request is ignored, and
  // Vulkan with it.
  config.device_class = "phone";
  std::vector<std::string> arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_TRUE(ContainsArgument(arguments, "--in-process-gpu"));
  EXPECT_FALSE(ContainsArgument(arguments, "--use-vulkan=native"));
}

TEST(NWebAuraShellTest, IsolatedTabletGlDoesNotImplicitlyEnableGraphite) {
  AuraStartupConfig config;
  config.device_class = "tablet";
  config.ui_family = "aura_tablet";
  config.gpu_process = "separate";
  config.skia_backend = "gl";
  OhosChromeMainRunner runner;
  const auto arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_FALSE(ContainsArgument(arguments, "--in-process-gpu"));
  EXPECT_TRUE(ContainsArgument(arguments, "--disable-skia-graphite"));
  EXPECT_TRUE(ContainsArgument(arguments, "--disable-features=Vulkan"));
  EXPECT_FALSE(ContainsArgument(arguments, "--use-vulkan=native"));
}

TEST(NWebAuraShellTest, GraphiteRequiresSeparateGpuAndKeepsGaneshAvailable) {
  OhosChromeMainRunner runner;
  AuraStartupConfig config;
  config.skia_backend = "graphite";
  config.gpu_process = "separate";
  for (const std::string device : {"phone", "tablet"}) {
    config.device_class = device;
    config.experimental_phone_fork = device == "phone";
    const auto arguments = runner.BuildArgumentsForTesting(config);
    EXPECT_TRUE(ContainsArgument(arguments, "--enable-skia-graphite"));
    EXPECT_TRUE(ContainsArgument(arguments, "--skia-graphite-dawn-backend=vulkan"));
    EXPECT_TRUE(ContainsArgument(arguments, "--use-vulkan=native"));
  }
  config.device_class = "phone";
  config.experimental_phone_fork = false;
  EXPECT_FALSE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                                "--enable-skia-graphite"));
  config.device_class = "tablet";
  config.skia_backend = "vulkan";
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--disable-skia-graphite"));
}

TEST(NWebAuraShellTest,
     PhoneForkDefaultsToInProcessGpuAndAllowsExplicitGlRelay) {
  AuraStartupConfig config;
  config.device_class = "phone";
  OhosChromeMainRunner runner;
  EXPECT_FALSE(config.experimental_phone_fork);
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--single-process"));
  EXPECT_FALSE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                                "--ohos-phone-fork"));
  config.experimental_phone_fork = true;
  auto arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_TRUE(ContainsArgument(arguments, "--ohos-phone-fork"));
  EXPECT_FALSE(ContainsArgument(arguments, "--single-process"));
  EXPECT_TRUE(ContainsArgument(arguments, "--in-process-gpu"));
  EXPECT_TRUE(ContainsArgument(arguments, "--renderer-process-limit=16"));

  // Separate GPU on phone fork uses shared OH_NativeBuffers, so both Skia
  // Vulkan and ANGLE Vulkan work without child-side OHNativeWindow access.
  config.gpu_process = "separate";
  config.skia_backend = "vulkan";
  arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_FALSE(ContainsArgument(arguments, "--in-process-gpu"));
  EXPECT_TRUE(ContainsArgument(arguments, "--use-vulkan=native"));
  config.angle_backend = "vulkan";
  arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_TRUE(ContainsArgument(arguments, "--use-angle=vulkan"));
  EXPECT_FALSE(ContainsArgument(arguments, "--use-angle=gles-egl"));
}

TEST(NWebAuraShellTest, ChromiumArgumentsFollowAngleBackend) {
  AuraStartupConfig config;
  OhosChromeMainRunner runner;
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--use-angle=gles-egl"));

  config.angle_backend = "vulkan";
  std::vector<std::string> arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_TRUE(ContainsArgument(arguments, "--use-angle=vulkan"));
  EXPECT_FALSE(ContainsArgument(arguments, "--use-angle=gles-egl"));

  config.angle_backend = "metal";
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--use-angle=gles-egl"));
}

TEST(NWebAuraShellTest, ChromiumArgumentsEnforceJitlessWasmPhoneFallback) {
  AuraStartupConfig config;
  config.device_class = "phone";
  config.ui_family = "mobile_phone";
  config.user_data_dir = "/data/storage/el2/base/files/chromium-profile";
  config.application_locale = "zh-CN";
  config.color_scheme = "dark";

  OhosChromeMainRunner runner;
  const std::vector<std::string> arguments =
      runner.BuildArgumentsForTesting(config);

  EXPECT_FALSE(
      ContainsArgument(arguments, "--js-flags=--jitless --wasm-jitless"));
  EXPECT_TRUE(ContainsArgument(arguments, "--hide-crash-restore-bubble"));
  EXPECT_TRUE(ContainsArgument(arguments, "--use-gl=angle"));
  EXPECT_TRUE(ContainsArgument(arguments, "--use-angle=gles-egl"));
  EXPECT_TRUE(ContainsArgument(arguments, "--use-mobile-user-agent"));
  EXPECT_TRUE(ContainsArgument(arguments, "--single-process"));
  EXPECT_TRUE(ContainsArgument(
      arguments,
      "--user-data-dir=/data/storage/el2/base/files/chromium-profile"));
  EXPECT_TRUE(ContainsArgument(arguments, "--lang=zh-CN"));
  EXPECT_TRUE(ContainsArgument(arguments, "--ohos-color-scheme=dark"));
#if defined(OHOS_ENABLE_REMOTE_DEBUGGING)
  EXPECT_TRUE(ContainsArgument(arguments, "--remote-debugging-address=127.0.0.1"));
  EXPECT_TRUE(ContainsArgument(arguments, "--remote-debugging-port=9222"));
#else
  EXPECT_FALSE(ContainsArgument(arguments, "--remote-debugging-address=127.0.0.1"));
  EXPECT_FALSE(ContainsArgument(arguments, "--remote-debugging-port=9222"));
#endif
  EXPECT_TRUE(ContainsArgument(arguments, kChromiumHomeUrl));
  EXPECT_FALSE(ContainsArgument(arguments, "--no-expose-wasm"));
}

TEST(NWebAuraShellTest, HeadlessRuntimeHasNoWindowGlOrDebugPorts) {
  AuraStartupConfig config;
  config.headless = true;

  OhosChromeMainRunner runner;
  const std::vector<std::string> arguments =
      runner.BuildArgumentsForTesting(config);

  EXPECT_TRUE(ContainsArgument(arguments, "--no-startup-window"));
  EXPECT_TRUE(ContainsArgument(arguments, "--ohos-enable-sync"));
  EXPECT_TRUE(ContainsArgument(arguments, "--disable-gpu"));
  EXPECT_FALSE(ContainsArgument(arguments, "--use-gl=angle"));
  EXPECT_FALSE(ContainsArgument(arguments, "--remote-debugging-port=9222"));
  EXPECT_FALSE(ContainsArgument(arguments, kChromiumHomeUrl));
}

TEST(NWebAuraShellTest, AdditionalSwitchesCannotEnableRemoteDebugging) {
  AuraStartupConfig config;
  config.additional_switches = {
      {"remote-debugging-port", "9234"},
      {"remote-debugging-pipe", ""},
      {"remote-debugging-address", "0.0.0.0"},
  };
  OhosChromeMainRunner runner;
  for (bool headless : {false, true}) {
    config.headless = headless;
    const auto args = runner.BuildArgumentsForTesting(config);
    EXPECT_FALSE(ContainsArgument(args, "--remote-debugging-port=9234"));
    EXPECT_FALSE(ContainsArgument(args, "--remote-debugging-pipe"));
    EXPECT_FALSE(ContainsArgument(args, "--remote-debugging-address=0.0.0.0"));
  }
}

TEST(NWebAuraShellTest, AdditionalSwitchesAreAppended) {
  AuraStartupConfig config;
  config.headless = true;
  config.additional_switches = {
      {"sync-url", "http://192.168.1.20:8295/v2"},
      {"enable-logging", ""},
      {"--no-sandbox", ""},
      {"Bad Key", "x"},
  };

  OhosChromeMainRunner runner;
  const std::vector<std::string> arguments =
      runner.BuildArgumentsForTesting(config);

  EXPECT_TRUE(
      ContainsArgument(arguments, "--sync-url=http://192.168.1.20:8295/v2"));
  EXPECT_TRUE(ContainsArgument(arguments, "--enable-logging"));
  EXPECT_FALSE(ContainsArgument(arguments, "----no-sandbox"));
  EXPECT_FALSE(ContainsArgument(arguments, "--Bad Key=x"));
}

// A second --enable-features would replace the engine's list, so a shell's
// feature lists are merged into it.
TEST(NWebAuraShellTest, AdditionalFeatureListsAreMerged) {
  AuraStartupConfig config;
  config.headless = true;
  config.ui_family = "mobile_phone";
  config.additional_switches = {
      {"enable-features", "OhosZeroCopyVideo"},
      {"disable-features", "Foo"},
      {"disable-features", "Bar"},
      {"enable-blink-features", "Baz"},
      {"enable-features", ""},
  };

  OhosChromeMainRunner runner;
  const std::vector<std::string> arguments =
      runner.BuildArgumentsForTesting(config);

  const auto count = [&arguments](const std::string& prefix) {
    return std::ranges::count_if(arguments, [&prefix](const std::string& a) {
      return a.rfind(prefix, 0) == 0;
    });
  };
  EXPECT_EQ(1, count("--enable-features="));
  EXPECT_EQ(1, count("--disable-features="));
  EXPECT_EQ(1, count("--enable-blink-features="));
  EXPECT_TRUE(ContainsArgument(
      arguments,
      "--enable-features=UseOzonePlatform,OverlayScrollbar,"
      "OhosExternalPopupMenus,TouchTextEditingRedesign,OhosZeroCopyVideo"));
  EXPECT_TRUE(ContainsArgument(arguments, "--disable-features=Foo,Bar"));
  EXPECT_FALSE(ContainsArgument(arguments, "--enable-features"));
}

TEST(NWebAuraShellTest, JitlessFollowsTheStartupConfig) {
  AuraStartupConfig config;
  OhosChromeMainRunner runner;

  EXPECT_FALSE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                                "--js-flags=--jitless --wasm-jitless"));

  config.jitless = true;
  EXPECT_TRUE(ContainsArgument(runner.BuildArgumentsForTesting(config),
                               "--js-flags=--jitless --wasm-jitless"));
}

TEST(NWebAuraShellTest, ExplicitJitlessSurvivesAdditionalV8Flags) {
  AuraStartupConfig config;
  config.jitless = true;
  config.jit_compatibility = true;
  config.additional_switches = {{"js-flags", "--trace-gc --nojitless"}};
  OhosChromeMainRunner runner;
  const auto arguments = runner.BuildArgumentsForTesting(config);
  EXPECT_EQ(1, std::ranges::count_if(arguments, [](const std::string& argument) {
              return argument.starts_with("--js-flags=");
            }));
  EXPECT_TRUE(ContainsArgument(
      arguments, "--js-flags=--trace-gc --nojitless --jitless --wasm-jitless"));
}

TEST(NWebAuraShellTest, TabletUsesNativeChildProcessMode) {
  AuraStartupConfig config;
  config.device_class = "tablet";
  config.ui_family = "aura_tablet";

  OhosChromeMainRunner runner;
  const std::vector<std::string> arguments =
      runner.BuildArgumentsForTesting(config);

  EXPECT_TRUE(ContainsArgument(arguments, "--renderer-process-limit=16"));
  EXPECT_TRUE(ContainsArgument(arguments, "--use-gl=angle"));
  EXPECT_TRUE(ContainsArgument(arguments, "--use-angle=gles-egl"));
  EXPECT_FALSE(ContainsArgument(arguments, "--use-mobile-user-agent"));
  EXPECT_FALSE(ContainsArgument(arguments, "--single-process"));
}

TEST(NWebAuraShellTest, UnfoldedFoldableKeepsMobileProcessFeaturesEnabled) {
  AuraStartupConfig config;
  config.device_class = "foldable";
  config.is_foldable = true;
  config.ui_family = "mobile_large";

  OhosChromeMainRunner runner;
  const std::vector<std::string> arguments =
      runner.BuildArgumentsForTesting(config);

  EXPECT_TRUE(ContainsArgument(
      arguments,
      "--enable-features=UseOzonePlatform,OverlayScrollbar,"
      "OhosExternalPopupMenus,TouchTextEditingRedesign"));
  EXPECT_TRUE(ContainsArgument(
      arguments,
      "--enable-blink-features=BarcodeDetector,FaceDetector,"
      "TextDetector,WebShare,MediaCapture,ContactsManager,"
      "ContactsManagerExtraProperties,WebNFC,OrientationEvent,"
      "ImplicitRootScroller"));
}

TEST(NWebAuraShellTest, DisplayMetricsAreIndependentFromWindowBounds) {
  ui::UpdateOhosDisplayMetrics(gfx::Size(3120, 2080), 2.5f);
  const std::optional<ui::OhosDisplayMetrics> metrics =
      ui::GetOhosDisplayMetrics();

  ASSERT_TRUE(metrics.has_value());
  EXPECT_EQ(metrics->pixel_size.width(), 3120);
  EXPECT_EQ(metrics->pixel_size.height(), 2080);
  EXPECT_FLOAT_EQ(metrics->density, 2.5f);
}

TEST(NWebAuraShellTest, PopupWorkAreaTracksEmbeddedChromiumSurface) {
  base::test::SingleThreadTaskEnvironment task_environment;
  constexpr char kComponentId[] = "aura_shell_popup_work_area_test";
  void* native_window = reinterpret_cast<void*>(0x1234);

  ui::UpdateOhosDisplayMetrics(gfx::Size(3120, 2080), 2.0f);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(640, 320, 1600, 1200), 2.0f);

  ui::OhosScreen screen;
  const display::Display display =
      screen.GetDisplayNearestPoint(gfx::Point(800, 500));
  EXPECT_EQ(320, display.work_area().x());
  EXPECT_EQ(160, display.work_area().y());
  EXPECT_EQ(800, display.work_area().width());
  EXPECT_EQ(600, display.work_area().height());
  EXPECT_EQ(0, display.bounds().x());
  EXPECT_EQ(0, display.bounds().y());
  EXPECT_EQ(1560, display.bounds().width());
  EXPECT_EQ(1040, display.bounds().height());

  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, NativeResizePreservesAuthoritativeScreenOrigin) {
  OhosAuraShellHost host("aura_shell_geometry_test");
  void* native_window = reinterpret_cast<void*>(0x1234);

  host.OnSurfaceChanged(530.0, 357.0, 2091.0, 1394.0, 1.6);
  host.OnNativeSurfaceCreated(native_window, 0.0, 0.0, 2091.0, 1394.0);
  std::optional<ui::OhosNativeSurface> surface =
      ui::GetPrimaryOhosNativeSurface();
  ASSERT_TRUE(surface.has_value());
  EXPECT_EQ(530, surface->bounds.x());
  EXPECT_EQ(357, surface->bounds.y());
  EXPECT_EQ(2091, surface->bounds.width());
  EXPECT_EQ(1394, surface->bounds.height());

  host.OnNativeSurfaceChanged(native_window, 0.0, 0.0, 1800.0, 1200.0);
  surface = ui::GetPrimaryOhosNativeSurface();
  ASSERT_TRUE(surface.has_value());
  EXPECT_EQ(530, surface->bounds.x());
  EXPECT_EQ(357, surface->bounds.y());
  EXPECT_EQ(1800, surface->bounds.width());
  EXPECT_EQ(1200, surface->bounds.height());

  host.OnNativeSurfaceDestroyed(native_window);
}

TEST(NWebAuraShellTest, NativeResizeRebindsUnexpectedReplacementSurface) {
  OhosAuraShellHost host("aura_shell_fold_rebind_test");
  void* first_window = reinterpret_cast<void*>(0x1234);
  void* replacement_window = reinterpret_cast<void*>(0x5678);

  host.OnNativeSurfaceCreated(first_window, 0.0, 0.0, 1200.0, 800.0);
  host.OnNativeSurfaceChanged(replacement_window, 0.0, 0.0, 800.0, 1200.0);

  std::optional<ui::OhosNativeSurface> surface =
      ui::GetPrimaryOhosNativeSurface();
  ASSERT_TRUE(surface.has_value());
  EXPECT_EQ(replacement_window, surface->window);
  EXPECT_EQ(800, surface->bounds.width());
  EXPECT_EQ(1200, surface->bounds.height());

  host.OnNativeSurfaceDestroyed(replacement_window);
}

TEST(NWebAuraShellTest, SurfaceRecreationPreservesRootWindowBinding) {
  constexpr char kComponentId[] = "aura_shell_rebind_test";
  constexpr gfx::AcceleratedWidget kRootWidget = 900001;
  constexpr gfx::AcceleratedWidget kPopupWidget = 900002;
  void* first_window = reinterpret_cast<void*>(0x1234);
  void* replacement_window = reinterpret_cast<void*>(0x5678);

  ui::RegisterOhosNativeSurface(kComponentId, first_window,
                                gfx::Rect(10, 20, 800, 600), 1.5f);
  ASSERT_TRUE(ui::BindOhosNativeSurface(kRootWidget).has_value());
  EXPECT_FALSE(ui::BindOhosNativeSurface(kPopupWidget).has_value());

  ui::UnregisterOhosNativeSurface(kComponentId, first_window);
  ui::RegisterOhosNativeSurface(kComponentId, replacement_window,
                                gfx::Rect(30, 40, 1024, 768), 1.5f);

  std::optional<ui::OhosNativeSurface> rebound_surface =
      ui::GetOhosNativeSurface(kRootWidget);
  ASSERT_TRUE(rebound_surface.has_value());
  EXPECT_EQ(replacement_window, rebound_surface->window);
  EXPECT_EQ(30, rebound_surface->bounds.x());
  EXPECT_EQ(40, rebound_surface->bounds.y());
  EXPECT_EQ(1024, rebound_surface->bounds.width());
  EXPECT_EQ(768, rebound_surface->bounds.height());
  EXPECT_FALSE(ui::GetOhosNativeSurface(kPopupWidget).has_value());

  ui::UnregisterOhosNativeSurface(kComponentId, replacement_window);
  ui::UnbindOhosNativeSurface(kPopupWidget);
  ui::UnbindOhosNativeSurface(kRootWidget);
}

TEST(NWebAuraShellTest, TopmostLogicalWindowReceivesInputWithoutOwnSurface) {
  constexpr gfx::AcceleratedWidget kRootWidget = 900011;
  constexpr gfx::AcceleratedWidget kPopupWidget = 900012;

  ui::RegisterOhosLogicalWindow(kRootWidget, gfx::Rect(0, 0, 1200, 800));
  ui::SetOhosLogicalWindowVisible(kRootWidget, true);
  ui::RegisterOhosLogicalWindow(kPopupWidget, gfx::Rect(700, 40, 360, 520));
  ui::SetOhosLogicalWindowVisible(kPopupWidget, true);

  EXPECT_EQ(kPopupWidget,
            ui::GetOhosAcceleratedWidgetAtScreenPoint(gfx::Point(800, 100)));
  EXPECT_EQ(kRootWidget,
            ui::GetOhosAcceleratedWidgetAtScreenPoint(gfx::Point(100, 100)));
  EXPECT_FALSE(ui::GetOhosNativeSurface(kPopupWidget).has_value());

  ui::SetOhosLogicalWindowVisible(kPopupWidget, false);
  EXPECT_EQ(kRootWidget,
            ui::GetOhosAcceleratedWidgetAtScreenPoint(gfx::Point(800, 100)));

  ui::UnregisterOhosLogicalWindow(kPopupWidget);
  ui::UnregisterOhosLogicalWindow(kRootWidget);
}

TEST(NWebAuraShellTest, NewPressRecoversFromStalePopupInputCapture) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  constexpr gfx::AcceleratedWidget kRootWidget = 900013;
  constexpr gfx::AcceleratedWidget kPopupWidget = 900014;

  ui::RegisterOhosLogicalWindow(kRootWidget, gfx::Rect(0, 0, 1200, 800));
  ui::SetOhosLogicalWindowVisible(kRootWidget, true);
  ui::RegisterOhosLogicalWindow(kPopupWidget, gfx::Rect(700, 40, 360, 520));

  ui::TouchEvent root_touch(
      ui::EventType::kTouchPressed, gfx::PointF(100, 100),
      gfx::PointF(100, 100), base::TimeTicks::Now(),
      ui::PointerDetails(ui::EventPointerType::kTouch, 7));
  EXPECT_EQ(kRootWidget,
            event_source.ResolveDispatchTargetForTesting(&root_touch));

  ui::SetOhosLogicalWindowVisible(kPopupWidget, true);
  ui::TouchEvent popup_touch(
      ui::EventType::kTouchPressed, gfx::PointF(800, 100),
      gfx::PointF(800, 100), base::TimeTicks::Now(),
      ui::PointerDetails(ui::EventPointerType::kTouch, 7));
  EXPECT_EQ(kPopupWidget,
            event_source.ResolveDispatchTargetForTesting(&popup_touch));

  ui::SetOhosLogicalWindowVisible(kPopupWidget, false);
  ui::MouseEvent root_mouse(ui::EventType::kMousePressed, gfx::PointF(100, 100),
                            gfx::PointF(100, 100), base::TimeTicks::Now(),
                            ui::EF_LEFT_MOUSE_BUTTON, ui::EF_LEFT_MOUSE_BUTTON);
  EXPECT_EQ(kRootWidget,
            event_source.ResolveDispatchTargetForTesting(&root_mouse));

  ui::SetOhosLogicalWindowVisible(kPopupWidget, true);
  ui::MouseEvent popup_mouse(ui::EventType::kMousePressed,
                             gfx::PointF(800, 100), gfx::PointF(800, 100),
                             base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
                             ui::EF_LEFT_MOUSE_BUTTON);
  EXPECT_EQ(kPopupWidget,
            event_source.ResolveDispatchTargetForTesting(&popup_mouse));

  ui::UnregisterOhosLogicalWindow(kPopupWidget);
  ui::UnregisterOhosLogicalWindow(kRootWidget);
}

TEST(NWebAuraShellTest, AuxiliarySurfaceTargetPreventsSheetTouchThrough) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  constexpr gfx::AcceleratedWidget kRootWidget = 900017;
  constexpr gfx::AcceleratedWidget kPopupWidget = 900018;

  ui::RegisterOhosLogicalWindow(kRootWidget, gfx::Rect(0, 0, 1200, 800));
  ui::SetOhosLogicalWindowVisible(kRootWidget, true);
  ui::RegisterOhosLogicalWindow(kPopupWidget, gfx::Rect(700, 40, 360, 520));
  ui::SetOhosLogicalWindowVisible(kPopupWidget, true);

  ui::TouchEvent sheet_press(
      ui::EventType::kTouchPressed, gfx::PointF(40, 80), gfx::PointF(100, 100),
      base::TimeTicks::Now(),
      ui::PointerDetails(ui::EventPointerType::kTouch, 9));
  EXPECT_EQ(kPopupWidget, event_source.ResolveDispatchTargetForTesting(
                              &sheet_press, kPopupWidget));

  ui::TouchEvent sheet_move(
      ui::EventType::kTouchMoved, gfx::PointF(40, 160), gfx::PointF(100, 180),
      base::TimeTicks::Now(),
      ui::PointerDetails(ui::EventPointerType::kTouch, 9));
  EXPECT_EQ(kPopupWidget,
            event_source.ResolveDispatchTargetForTesting(&sheet_move));

  ui::UnregisterOhosLogicalWindow(kPopupWidget);
  ui::UnregisterOhosLogicalWindow(kRootWidget);
}

TEST(NWebAuraShellTest, ExplicitSurfaceTargetAllowsNestedPopupHitTesting) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  constexpr gfx::AcceleratedWidget kRootWidget = 900019;
  constexpr gfx::AcceleratedWidget kPopupWidget = 900020;

  ui::RegisterOhosLogicalWindow(kRootWidget, gfx::Rect(0, 0, 1200, 800));
  ui::SetOhosLogicalWindowVisible(kRootWidget, true);
  ui::RegisterOhosLogicalWindow(kPopupWidget, gfx::Rect(700, 40, 360, 520));
  ui::SetOhosLogicalWindowVisible(kPopupWidget, true);

  ui::TouchEvent popup_touch(
      ui::EventType::kTouchPressed, gfx::PointF(800, 100),
      gfx::PointF(800, 100), base::TimeTicks::Now(),
      ui::PointerDetails(ui::EventPointerType::kTouch, 11));
  EXPECT_EQ(kPopupWidget, event_source.ResolveDispatchTargetForTesting(
                              &popup_touch, kRootWidget));

  ui::MouseEvent popup_mouse(ui::EventType::kMousePressed,
                             gfx::PointF(800, 100), gfx::PointF(800, 100),
                             base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
                             ui::EF_LEFT_MOUSE_BUTTON);
  EXPECT_EQ(kPopupWidget, event_source.ResolveDispatchTargetForTesting(
                              &popup_mouse, kRootWidget));

  ui::UnregisterOhosLogicalWindow(kPopupWidget);
  ui::UnregisterOhosLogicalWindow(kRootWidget);
}

TEST(NWebAuraShellTest, BoundRootSurfaceIsThePrimaryInputWindow) {
  constexpr char kComponentId[] = "aura_shell_primary_input_test";
  constexpr gfx::AcceleratedWidget kRootWidget = 900015;
  constexpr gfx::AcceleratedWidget kPopupWidget = 900016;
  void* native_window = reinterpret_cast<void*>(0x1234);

  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(76, 151, 2090, 1394), 1.6125f);
  ASSERT_TRUE(ui::BindOhosNativeSurface(kRootWidget).has_value());
  ui::RegisterOhosLogicalWindow(kRootWidget, gfx::Rect(76, 151, 2090, 1394));
  ui::RegisterOhosLogicalWindow(kPopupWidget, gfx::Rect(1550, 340, 570, 1150));

  EXPECT_TRUE(ui::IsOhosPrimaryLogicalWindow(kRootWidget));
  EXPECT_FALSE(ui::IsOhosPrimaryLogicalWindow(kPopupWidget));

  ui::UnregisterOhosLogicalWindow(kPopupWidget);
  ui::UnregisterOhosLogicalWindow(kRootWidget);
  ui::UnbindOhosNativeSurface(kRootWidget);
  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
}

TEST(NWebAuraShellTest, AuxiliaryWindowBindsExactSheetSurfaceAndCloses) {
  constexpr gfx::AcceleratedWidget kWidget = 900021;
  constexpr char kComponentId[] = "aura_aux_900021";
  void* native_window = reinterpret_cast<void*>(0x9876);
  std::vector<ui::OhosLogicalWindowState> states;
  bool close_requested = false;

  EXPECT_FALSE(ui::BindOhosNativeSurface(kWidget).has_value());
  ui::RegisterOhosLogicalWindow(kWidget, gfx::Rect(40, 80, 720, 900));
  ui::SetOhosLogicalWindowCloseCallback(
      kWidget, base::BindRepeating([](bool* requested) { *requested = true; },
                                   base::Unretained(&close_requested)));
  ui::SetOhosLogicalWindowStateCallback(base::BindRepeating(
      [](std::vector<ui::OhosLogicalWindowState>* events,
         const ui::OhosLogicalWindowState& state) { events->push_back(state); },
      base::Unretained(&states)));

  ui::SetOhosLogicalWindowVisible(kWidget, true);
  ASSERT_FALSE(states.empty());
  EXPECT_EQ(kWidget, states.back().widget);
  EXPECT_TRUE(states.back().auxiliary);
  EXPECT_TRUE(states.back().visible);

  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(0, 0, 720, 900), 2.0f);
  std::optional<ui::OhosNativeSurface> surface =
      ui::GetOhosNativeSurface(kWidget);
  ASSERT_TRUE(surface.has_value());
  EXPECT_EQ(native_window, surface->window);
  EXPECT_EQ(kWidget,
            ui::GetOhosAcceleratedWidgetForNativeSurface(kComponentId));
  EXPECT_TRUE(ui::RequestCloseOhosLogicalWindow(kWidget));
  EXPECT_TRUE(close_requested);

  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
  ui::UnregisterOhosLogicalWindow(kWidget);
  ASSERT_FALSE(states.empty());
  EXPECT_TRUE(states.back().destroyed);
  ui::UnbindOhosNativeSurface(kWidget);
  ui::SetOhosLogicalWindowStateCallback({});
}

TEST(NWebAuraShellTest, PwaWindowBindsExactAbilitySurfaceAndBecomesPrimary) {
  constexpr gfx::AcceleratedWidget kWidget = 900022;
  constexpr char kComponentId[] = "aura_pwa_900022";
  void* native_window = reinterpret_cast<void*>(0x9877);
  std::vector<ui::OhosLogicalWindowState> states;
  gfx::Rect callback_bounds;

  EXPECT_FALSE(ui::BindOhosNativeSurface(kWidget).has_value());
  ui::ExpectOhosNativeSurface(kWidget);
  EXPECT_TRUE(ui::IsOhosNativeSurfaceExpected(kWidget));
  ui::RegisterOhosLogicalWindow(kWidget, gfx::Rect(40, 80, 720, 900));
  ui::SetOhosNativeSurfaceBoundsCallback(
      kWidget, base::BindRepeating([](gfx::Rect* observed, gfx::Rect bounds,
                                      float) { *observed = bounds; },
                                   base::Unretained(&callback_bounds)));
  ui::SetOhosLogicalWindowStateCallback(base::BindRepeating(
      [](std::vector<ui::OhosLogicalWindowState>* events,
         const ui::OhosLogicalWindowState& state) { events->push_back(state); },
      base::Unretained(&states)));
  ui::SetOhosLogicalWindowVisible(kWidget, true);
  ASSERT_FALSE(states.empty());
  EXPECT_TRUE(states.back().auxiliary);
  const size_t before_replay = states.size();
  const uint64_t stacking_order = states.back().stacking_order;
  ui::ReplayOhosAuxiliaryWindowState(kWidget);
  ASSERT_EQ(before_replay + 1, states.size());
  EXPECT_EQ(kWidget, states.back().widget);
  EXPECT_EQ(stacking_order, states.back().stacking_order);

  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(120, 160, 1200, 800), 2.0f);
  std::optional<ui::OhosNativeSurface> surface =
      ui::GetOhosNativeSurface(kWidget);
  ASSERT_TRUE(surface.has_value());
  EXPECT_EQ(native_window, surface->window);
  EXPECT_EQ(120, callback_bounds.x());
  EXPECT_EQ(160, callback_bounds.y());
  EXPECT_EQ(1200, callback_bounds.width());
  EXPECT_EQ(800, callback_bounds.height());
  EXPECT_TRUE(
      ui::WaitForOhosNativeSurface(kWidget, base::Milliseconds(1)).has_value());
  EXPECT_TRUE(ui::IsOhosPrimaryLogicalWindow(kWidget));
  const size_t hosted_count = states.size();
  ui::ReplayOhosAuxiliaryWindowState(kWidget);
  EXPECT_EQ(hosted_count, states.size());
  // Getting a surface of its own is not the window going away: the shell
  // would close the window it had just opened.
  ASSERT_FALSE(states.empty());
  EXPECT_FALSE(states.back().destroyed);
  const auto component_id =
      ui::GetOhosNativeSurfaceComponentIdForWidget(kWidget);
  ASSERT_TRUE(component_id.has_value());
  EXPECT_EQ(kComponentId, *component_id);

  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
  ui::UnregisterOhosLogicalWindow(kWidget);
  ui::SetOhosNativeSurfaceBoundsCallback(kWidget, {});
  ui::UnbindOhosNativeSurface(kWidget);
  ui::SetOhosLogicalWindowStateCallback({});
}

TEST(NWebAuraShellTest, ApplicationWindowIdsFollowBoundChromiumWidgets) {
  constexpr gfx::AcceleratedWidget kMainWidget = 900023;
  constexpr gfx::AcceleratedWidget kPwaWidget = 900024;
  constexpr char kMainComponent[] = "aura_shell_window_id_test";
  constexpr char kPwaComponent[] = "aura_pwa_900024";
  void* main_window = reinterpret_cast<void*>(0x9880);
  void* pwa_window = reinterpret_cast<void*>(0x9881);

  ui::RegisterOhosNativeSurface(kMainComponent, main_window,
                                gfx::Rect(0, 0, 1200, 800), 2.0f);
  ASSERT_TRUE(ui::BindOhosNativeSurface(kMainWidget).has_value());
  EXPECT_FALSE(ui::BindOhosNativeSurface(kPwaWidget).has_value());
  ui::RegisterOhosLogicalWindow(kPwaWidget, gfx::Rect(0, 0, 800, 600));
  ui::RegisterOhosNativeSurface(kPwaComponent, pwa_window,
                                gfx::Rect(100, 100, 800, 600), 2.0f);
  ui::SetOhosApplicationWindowId(101);
  ui::SetOhosApplicationWindowIdForNativeSurface(kMainComponent, 101);
  ui::SetOhosApplicationWindowIdForNativeSurface(kPwaComponent, 202);

  EXPECT_EQ(101, ui::GetOhosApplicationWindowIdForWidget(kMainWidget));
  EXPECT_EQ(202, ui::GetOhosApplicationWindowIdForWidget(kPwaWidget));
  EXPECT_EQ(101, ui::GetOhosApplicationWindowId());

  ui::UnregisterOhosNativeSurface(kPwaComponent, pwa_window);
  ui::UnregisterOhosNativeSurface(kMainComponent, main_window);
  ui::UnregisterOhosLogicalWindow(kPwaWidget);
  ui::UnbindOhosNativeSurface(kPwaWidget);
  ui::UnbindOhosNativeSurface(kMainWidget);
}

TEST(NWebAuraShellTest, SeparateWindowsOpenAsForegroundTabs) {
  EXPECT_EQ(WindowOpenDisposition::kNewForegroundTab,
            GetPlatformAdjustedWindowOpenDisposition(
                WindowOpenDisposition::kNewPopup));
  EXPECT_EQ(WindowOpenDisposition::kNewForegroundTab,
            GetPlatformAdjustedWindowOpenDisposition(
                WindowOpenDisposition::kNewWindow));
  EXPECT_EQ(WindowOpenDisposition::kNewBackgroundTab,
            GetPlatformAdjustedWindowOpenDisposition(
                WindowOpenDisposition::kNewBackgroundTab));
  EXPECT_EQ(WindowOpenDisposition::kCurrentTab,
            GetPlatformAdjustedWindowOpenDisposition(
                WindowOpenDisposition::kCurrentTab));
}

TEST(NWebAuraShellTest, HardwareKeyMapsDomCodeAndTracksRepeat) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  OhosAuraInputRouter router;

  // ARKUI_KEYCODE_A = 2017, ARKUI_KEY_EVENT_DOWN = 0, UP = 1.
  EXPECT_TRUE(router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2017,"keyText":"a","dispatchSource":"native"})"));
  EXPECT_EQ(ui::DomCode::US_A, router.last_key_dom_code_for_testing());
  EXPECT_EQ(0, router.last_key_event_flags_for_testing() & ui::EF_IS_REPEAT);

  // Repeated KEY_DOWN while held sets EF_IS_REPEAT.
  EXPECT_TRUE(router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2017,"keyText":"a","dispatchSource":"native"})"));
  EXPECT_NE(0, router.last_key_event_flags_for_testing() & ui::EF_IS_REPEAT);

  // Release clears pressed state so next press is not marked repeat.
  EXPECT_TRUE(router.DispatchKeyEvent(
      R"({"action":1,"keyCode":2017,"keyText":"","dispatchSource":"native"})"));
  EXPECT_EQ(0, router.last_key_event_flags_for_testing() & ui::EF_IS_REPEAT);
  EXPECT_TRUE(router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2017,"keyText":"a","dispatchSource":"native"})"));
  EXPECT_EQ(0, router.last_key_event_flags_for_testing() & ui::EF_IS_REPEAT);
}

TEST(NWebAuraShellTest, NativeWheelScalesDetentsAndTouchpadScrollsAndPinches) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  OhosAuraInputRouter router;

  // Native mouse wheel reports 15 deg per detent; scale by kWheelDelta/15 = 8.
  router.DispatchPointerEvent(
      R"({"action":2,"axisAction":2,"pointerType":"wheel","dispatchSource":"native","toolType":3,"x":100,"y":100,"deltaX":0,"deltaY":-15,"pinchScale":1.0,"hasPinchAxis":false})");
  EXPECT_EQ(-120, router.last_wheel_offset_y_for_testing());
  EXPECT_FALSE(router.pinch_active_for_testing());

  // Touchpad two-finger scroll (toolType=4) enters touchpad scroll stream and
  // finishes cleanly on ACTION_END (3).
  router.DispatchPointerEvent(
      R"({"action":1,"axisAction":1,"pointerType":"wheel","dispatchSource":"native","toolType":4,"x":100,"y":100,"deltaX":0,"deltaY":-12.5,"hasPinchAxis":false})");
  EXPECT_TRUE(router.touchpad_scroll_active_for_testing());
  router.DispatchPointerEvent(
      R"({"action":3,"axisAction":3,"pointerType":"wheel","dispatchSource":"native","toolType":4,"x":100,"y":100,"deltaX":0,"deltaY":0,"hasPinchAxis":false})");
  EXPECT_FALSE(router.touchpad_scroll_active_for_testing());

  // Pinch respects hasPinchAxis=true and ends cleanly on ACTION_END.
  router.DispatchPointerEvent(
      R"({"action":1,"axisAction":1,"pointerType":"wheel","dispatchSource":"native","toolType":4,"x":100,"y":100,"deltaX":0,"deltaY":0,"pinchScale":1.0,"hasPinchAxis":true})");
  EXPECT_TRUE(router.pinch_active_for_testing());
  router.DispatchPointerEvent(
      R"({"action":3,"axisAction":3,"pointerType":"wheel","dispatchSource":"native","toolType":4,"x":100,"y":100,"deltaX":0,"deltaY":0,"pinchScale":1.25,"hasPinchAxis":true})");
  EXPECT_FALSE(router.pinch_active_for_testing());
}

TEST(NWebAuraShellTest, AuxiliarySurfaceInheritsRealDisplayDensity) {
  ui::UpdateOhosDisplayMetrics(gfx::Size(1316, 2832), 3.25f);
  OhosAuraShellHost aux_host("aura_aux_density_test");
  void* aux_window = reinterpret_cast<void*>(0x4321);

  aux_host.OnNativeSurfaceCreated(aux_window, 0.0, 0.0, 800.0, 600.0);
  EXPECT_DOUBLE_EQ(3.25, aux_host.surface_state().density);

  aux_host.OnNativeSurfaceDestroyed(aux_window);
}

TEST(NWebAuraShellTest, PopupWorkAreaSubtractsViewportBottomInset) {
  base::test::SingleThreadTaskEnvironment task_environment;
  constexpr char kComponentId[] = "aura_shell_inset_work_area_test";
  constexpr gfx::AcceleratedWidget kWidget = 900031;
  void* native_window = reinterpret_cast<void*>(0x7777);

  ui::UpdateOhosDisplayMetrics(gfx::Size(1316, 2832), 3.5f);
  ui::RegisterOhosNativeSurface(kComponentId, native_window,
                                gfx::Rect(0, 0, 1316, 2832), 3.5f);
  ASSERT_TRUE(ui::BindOhosNativeSurface(kWidget).has_value());
  ui::SetOhosViewportBottomInset(kWidget, 280);

  ui::OhosScreen screen;
  const display::Display display = screen.GetDisplayForAcceleratedWidget(kWidget);
  EXPECT_EQ(376, display.work_area().width());
  EXPECT_EQ(809 - 280, display.work_area().height());

  // Large insets still preserve a minimum 120 dip band.
  ui::SetOhosViewportBottomInset(kWidget, 999);
  const display::Display clamped = screen.GetDisplayForAcceleratedWidget(kWidget);
  EXPECT_EQ(120, clamped.work_area().height());

  ui::SetOhosViewportBottomInset(kWidget, 0);
  ui::UnregisterOhosNativeSurface(kComponentId, native_window);
  ui::UnbindOhosNativeSurface(kWidget);
}

TEST(NWebAuraShellTest, MouseCancelHoverCoordsAndKeyBackBehavior) {
  base::test::SingleThreadTaskEnvironment task_environment;
  ui::OhosEventSource event_source;
  OhosAuraInputRouter router;

  // Physical KEYCODE_BACK (2) returns false so ArkUI onBackPress() handles it.
  EXPECT_FALSE(router.DispatchKeyEvent(
      R"({"action":0,"keyCode":2,"keyText":"","dispatchSource":"native"})"));

  // Mouse move records last pointer location without triggering duplicate
  // suppression; hover_enter/hover_exit with useLastPointer preserve coords.
  router.DispatchPointerEvent(
      R"({"action":2,"pointerType":"mouse","dispatchSource":"native","pointerId":0,"button":-1,"x":240,"y":360,"physicalPixels":true})");
  EXPECT_DOUBLE_EQ(240.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(360.0, router.last_pointer_y_for_testing());
  EXPECT_TRUE(ui::IsOhosMousePointerActive());

  router.DispatchPointerEvent(
      R"({"action":15,"pointerType":"hover_enter","dispatchSource":"native","pointerId":0,"button":-1,"x":0,"y":0,"useLastPointer":true,"physicalPixels":true})");
  EXPECT_EQ(static_cast<int>(ui::EventType::kMouseEntered),
            router.last_dispatched_event_type_for_testing());
  EXPECT_DOUBLE_EQ(240.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(360.0, router.last_pointer_y_for_testing());

  router.DispatchPointerEvent(
      R"({"action":14,"pointerType":"hover_exit","dispatchSource":"native","pointerId":0,"button":-1,"x":0,"y":0,"useLastPointer":true,"physicalPixels":true})");
  EXPECT_EQ(static_cast<int>(ui::EventType::kMouseExited),
            router.last_dispatched_event_type_for_testing());
  EXPECT_DOUBLE_EQ(240.0, router.last_pointer_x_for_testing());
  EXPECT_DOUBLE_EQ(360.0, router.last_pointer_y_for_testing());

  // MOUSE_CANCEL (13) dispatches kMouseCaptureChanged and clears buttons.
  router.DispatchPointerEvent(
      R"({"action":0,"pointerType":"mouse","dispatchSource":"native","pointerId":0,"button":0,"x":240,"y":360,"physicalPixels":true})");
  EXPECT_NE(0, router.mouse_button_flags_for_testing());
  router.DispatchPointerEvent(
      R"({"action":13,"pointerType":"mouse","dispatchSource":"native","pointerId":0,"button":0,"x":240,"y":360,"physicalPixels":true})");
  EXPECT_EQ(0, router.mouse_button_flags_for_testing());
  EXPECT_EQ(static_cast<int>(ui::EventType::kMouseCaptureChanged),
            router.last_dispatched_event_type_for_testing());
}

}  // namespace
}  // namespace ohos_nweb
