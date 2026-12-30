// Copyright (c) 2026
// Licensed under the Apache License, Version 2.0.

#include "ohos_nweb/src/aura_shell/ohos_aura_input_router.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <time.h>
#include <utility>

#include "arkui/native_key_event.h"
#include "base/json/json_reader.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/values.h"
#include "ohos_nweb/src/nweb_hilog.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/gesture_event_details.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/events/pointer_details.h"
#include "ui/gfx/geometry/point_conversions.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/vector2d.h"
#include "ui/ozone/platform/ohos/ohos_event_source.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"

namespace ohos_nweb {
namespace {

constexpr base::TimeDelta kSameSourceDuplicateEventWindow =
    base::Milliseconds(16);
constexpr base::TimeDelta kCrossSourceDuplicateEventWindow =
    base::Milliseconds(250);
constexpr double kCrossSourcePointerSlop = 4.0;

// OHOS input never reports a touch size, so every touch reaches Aura with
// radius_x == radius_y == 0 and therefore touch_major == 0. Chromium treats a
// zero touch major as a low-quality panel and expands the tap slop region:
// gesture_detector.cc scales the squared slop by
// kExpandSlopFactorForZeroTouchMajor (4, i.e. twice the distance) unless
// HasNativeTouchMajor() is true, so the effective slop ends up roughly double
// the configured value. A scroll therefore does not begin until the finger has
// travelled that far -- the page sits still and then snaps to follow -- and
// swipes shorter than that are classified as taps. Reporting a plausible
// fingertip radius keeps has_native_touch_major true, so the detector uses the
// configured slop. Only the "is it zero" distinction matters here -- the exact
// value does not scale the slop, it just has to be non-zero and physically
// sane.
constexpr float kDefaultTouchRadiusDip = 10.0f;
constexpr float kDefaultStylusRadiusDip = 1.0f;
constexpr float kDefaultTouchForce = 1.0f;
// W3C Pointer Events: active stylus contact without hardware pressure must
// report 0.5 rather than 1.0 (which looks like maximum pressure to drawing apps).
constexpr float kDefaultStylusForce = 0.5f;

bool MouseButtonsMatch(int action, int first, int second) {
  return first == second || (action == 1 && (first < 0 || second < 0));
}

std::optional<double> FindNumber(const base::DictValue& dict,
                                 std::string_view key) {
  const base::Value* value = dict.Find(key);
  if (!value) {
    return std::nullopt;
  }
  if (value->is_int()) {
    return static_cast<double>(value->GetInt());
  }
  if (value->is_double()) {
    return value->GetDouble();
  }
  return std::nullopt;
}

std::optional<ui::EventType> ToTouchEventType(int action) {
  switch (action) {
    case 0:
      return ui::EventType::kTouchPressed;
    case 1:
      return ui::EventType::kTouchReleased;
    case 2:
      return ui::EventType::kTouchMoved;
    case 3:
      return ui::EventType::kTouchCancelled;
    default:
      return std::nullopt;
  }
}

constexpr base::TimeDelta kMaxEventClockSkew = base::Seconds(2);

std::optional<int64_t> ExtractEventTimestampNs(const base::DictValue& event) {
  std::optional<double> raw = FindNumber(event, "timestamp");
  if (!raw || !std::isfinite(*raw) || *raw <= 0.0 ||
      *raw >= static_cast<double>(std::numeric_limits<int64_t>::max())) {
    return std::nullopt;
  }
  return static_cast<int64_t>(*raw);
}

std::optional<base::TimeDelta> ReadBoottimeMinusMonotonic() {
#if defined(CLOCK_BOOTTIME) && defined(CLOCK_MONOTONIC)
  struct timespec mono = {};
  struct timespec boot = {};
  if (clock_gettime(CLOCK_MONOTONIC, &mono) == 0 &&
      clock_gettime(CLOCK_BOOTTIME, &boot) == 0) {
    const int64_t mono_ns =
        static_cast<int64_t>(mono.tv_sec) * 1000000000LL + mono.tv_nsec;
    const int64_t boot_ns =
        static_cast<int64_t>(boot.tv_sec) * 1000000000LL + boot.tv_nsec;
    return base::Nanoseconds(boot_ns - mono_ns);
  }
#endif
  return std::nullopt;
}

int ToMouseButtonFlag(int button) {
  switch (button) {
    case 0:
      return ui::EF_LEFT_MOUSE_BUTTON;
    case 1:
      return ui::EF_RIGHT_MOUSE_BUTTON;
    case 2:
      return ui::EF_MIDDLE_MOUSE_BUTTON;
    case 3:
      return ui::EF_BACK_MOUSE_BUTTON;
    case 4:
      return ui::EF_FORWARD_MOUSE_BUTTON;
    default:
      return 0;
  }
}

int ToWheelOffset(double value) {
  const int rounded = base::ClampRound<int>(value);
  if (rounded != 0 || value == 0) {
    return rounded;
  }
  return value > 0 ? 1 : -1;
}

std::optional<ui::OhosNativeSurface> ResolvePointerSurface(
    const std::string& component_id) {
  if (!component_id.empty()) {
    const gfx::AcceleratedWidget widget =
        ui::GetOhosAcceleratedWidgetForNativeSurface(component_id);
    if (widget != gfx::kNullAcceleratedWidget) {
      if (std::optional<ui::OhosNativeSurface> surface =
              ui::GetOhosNativeSurface(widget)) {
        return surface;
      }
    }
  }
  return ui::GetPrimaryOhosNativeSurface();
}

float ResolvePointerDensity(
    const std::optional<ui::OhosNativeSurface>& surface) {
  if (surface && surface->density > 0.0f) {
    return surface->density;
  }
  if (std::optional<ui::OhosDisplayMetrics> metrics =
          ui::GetOhosDisplayMetrics();
      metrics && metrics->density > 0.0f) {
    return metrics->density;
  }
  return 1.0f;
}

gfx::PointF ToRootLocation(
    const base::DictValue& event,
    const gfx::PointF& location,
    float density,
    bool physical_pixels,
    const std::optional<ui::OhosNativeSurface>& surface) {
  std::optional<double> root_x = FindNumber(event, "rootX");
  std::optional<double> root_y = FindNumber(event, "rootY");
  if (root_x && root_y) {
    const float scale = !physical_pixels && density > 0.0f ? density : 1.0f;
    gfx::PointF root_location(static_cast<float>(*root_x * scale),
                              static_cast<float>(*root_y * scale));
    if (event.FindBool("rootWindowRelative").value_or(false)) {
      if (surface) {
        root_location.Offset(surface->bounds.x(), surface->bounds.y());
      }
    }
    return root_location;
  }
  if (surface) {
    return gfx::PointF(location.x() + surface->bounds.x(),
                       location.y() + surface->bounds.y());
  }
  return location;
}

ui::KeyboardCode ToKeyboardCode(int key_code) {
  if (key_code >= ARKUI_KEYCODE_0 && key_code <= ARKUI_KEYCODE_9) {
    return static_cast<ui::KeyboardCode>(ui::VKEY_0 + key_code -
                                         ARKUI_KEYCODE_0);
  }
  if (key_code >= ARKUI_KEYCODE_A && key_code <= ARKUI_KEYCODE_Z) {
    return static_cast<ui::KeyboardCode>(ui::VKEY_A + key_code -
                                         ARKUI_KEYCODE_A);
  }
  if (key_code >= ARKUI_KEYCODE_F1 && key_code <= ARKUI_KEYCODE_F12) {
    return static_cast<ui::KeyboardCode>(ui::VKEY_F1 + key_code -
                                         ARKUI_KEYCODE_F1);
  }
  if (key_code >= ARKUI_KEYCODE_NUMPAD_0 &&
      key_code <= ARKUI_KEYCODE_NUMPAD_9) {
    return static_cast<ui::KeyboardCode>(ui::VKEY_NUMPAD0 + key_code -
                                         ARKUI_KEYCODE_NUMPAD_0);
  }

  switch (key_code) {
    case ARKUI_KEYCODE_DPAD_UP:
      return ui::VKEY_UP;
    case ARKUI_KEYCODE_DPAD_DOWN:
      return ui::VKEY_DOWN;
    case ARKUI_KEYCODE_DPAD_LEFT:
      return ui::VKEY_LEFT;
    case ARKUI_KEYCODE_DPAD_RIGHT:
      return ui::VKEY_RIGHT;
    case ARKUI_KEYCODE_DPAD_CENTER:
    case ARKUI_KEYCODE_ENTER:
    case ARKUI_KEYCODE_NUMPAD_ENTER:
      return ui::VKEY_RETURN;
    case ARKUI_KEYCODE_TAB:
      return ui::VKEY_TAB;
    case ARKUI_KEYCODE_SPACE:
      return ui::VKEY_SPACE;
    case ARKUI_KEYCODE_DEL:
      return ui::VKEY_BACK;
    case ARKUI_KEYCODE_FORWARD_DEL:
      return ui::VKEY_DELETE;
    case ARKUI_KEYCODE_ESCAPE:
      return ui::VKEY_ESCAPE;
    case ARKUI_KEYCODE_PAGE_UP:
      return ui::VKEY_PRIOR;
    case ARKUI_KEYCODE_PAGE_DOWN:
      return ui::VKEY_NEXT;
    case ARKUI_KEYCODE_MOVE_HOME:
      return ui::VKEY_HOME;
    case ARKUI_KEYCODE_MOVE_END:
      return ui::VKEY_END;
    case ARKUI_KEYCODE_INSERT:
      return ui::VKEY_INSERT;
    case ARKUI_KEYCODE_SHIFT_LEFT:
      return ui::VKEY_LSHIFT;
    case ARKUI_KEYCODE_SHIFT_RIGHT:
      return ui::VKEY_RSHIFT;
    case ARKUI_KEYCODE_CTRL_LEFT:
      return ui::VKEY_LCONTROL;
    case ARKUI_KEYCODE_CTRL_RIGHT:
      return ui::VKEY_RCONTROL;
    case ARKUI_KEYCODE_ALT_LEFT:
      return ui::VKEY_LMENU;
    case ARKUI_KEYCODE_ALT_RIGHT:
      return ui::VKEY_RMENU;
    case ARKUI_KEYCODE_META_LEFT:
      return ui::VKEY_LWIN;
    case ARKUI_KEYCODE_META_RIGHT:
      return ui::VKEY_RWIN;
    case ARKUI_KEYCODE_CAPS_LOCK:
      return ui::VKEY_CAPITAL;
    case ARKUI_KEYCODE_SCROLL_LOCK:
      return ui::VKEY_SCROLL;
    case ARKUI_KEYCODE_NUM_LOCK:
      return ui::VKEY_NUMLOCK;
    case ARKUI_KEYCODE_NUMPAD_DIVIDE:
      return ui::VKEY_DIVIDE;
    case ARKUI_KEYCODE_NUMPAD_MULTIPLY:
      return ui::VKEY_MULTIPLY;
    case ARKUI_KEYCODE_NUMPAD_SUBTRACT:
      return ui::VKEY_SUBTRACT;
    case ARKUI_KEYCODE_NUMPAD_ADD:
      return ui::VKEY_ADD;
    case ARKUI_KEYCODE_NUMPAD_DOT:
      return ui::VKEY_DECIMAL;
    case ARKUI_KEYCODE_MENU:
      return ui::VKEY_APPS;
    case ARKUI_KEYCODE_SYSRQ:
      return ui::VKEY_SNAPSHOT;
    case ARKUI_KEYCODE_BREAK:
      return ui::VKEY_PAUSE;
    case 10:  // OHOS KEYCODE_MEDIA_PLAY_PAUSE
    case ARKUI_KEYCODE_MEDIA_PLAY:
    case ARKUI_KEYCODE_MEDIA_PAUSE:
      return ui::VKEY_MEDIA_PLAY_PAUSE;
    case 11:  // OHOS KEYCODE_MEDIA_STOP
      return ui::VKEY_MEDIA_STOP;
    case 12:  // OHOS KEYCODE_MEDIA_NEXT
      return ui::VKEY_MEDIA_NEXT_TRACK;
    case 13:  // OHOS KEYCODE_MEDIA_PREVIOUS
      return ui::VKEY_MEDIA_PREV_TRACK;
    case ARKUI_KEYCODE_VOLUME_UP:
      return ui::VKEY_VOLUME_UP;
    case ARKUI_KEYCODE_VOLUME_DOWN:
      return ui::VKEY_VOLUME_DOWN;
    case ARKUI_KEYCODE_VOLUME_MUTE:
    case ARKUI_KEYCODE_MUTE:
      return ui::VKEY_VOLUME_MUTE;
    case ARKUI_KEYCODE_COMMA:
      return ui::VKEY_OEM_COMMA;
    case ARKUI_KEYCODE_PERIOD:
      return ui::VKEY_OEM_PERIOD;
    case ARKUI_KEYCODE_MINUS:
      return ui::VKEY_OEM_MINUS;
    case ARKUI_KEYCODE_EQUALS:
    case ARKUI_KEYCODE_PLUS:
    case ARKUI_KEYCODE_NUMPAD_EQUALS:
      return ui::VKEY_OEM_PLUS;
    case ARKUI_KEYCODE_SEMICOLON:
      return ui::VKEY_OEM_1;
    case ARKUI_KEYCODE_SLASH:
      return ui::VKEY_OEM_2;
    case ARKUI_KEYCODE_GRAVE:
      return ui::VKEY_OEM_3;
    case ARKUI_KEYCODE_LEFT_BRACKET:
      return ui::VKEY_OEM_4;
    case ARKUI_KEYCODE_BACKSLASH:
      return ui::VKEY_OEM_5;
    case ARKUI_KEYCODE_RIGHT_BRACKET:
      return ui::VKEY_OEM_6;
    case ARKUI_KEYCODE_APOSTROPHE:
      return ui::VKEY_OEM_7;
    default:
      return ui::VKEY_UNKNOWN;
  }
}

ui::DomCode ToDomCode(int key_code) {
  switch (key_code) {
    case ARKUI_KEYCODE_0:
      return ui::DomCode::DIGIT0;
    case ARKUI_KEYCODE_1:
      return ui::DomCode::DIGIT1;
    case ARKUI_KEYCODE_2:
      return ui::DomCode::DIGIT2;
    case ARKUI_KEYCODE_3:
      return ui::DomCode::DIGIT3;
    case ARKUI_KEYCODE_4:
      return ui::DomCode::DIGIT4;
    case ARKUI_KEYCODE_5:
      return ui::DomCode::DIGIT5;
    case ARKUI_KEYCODE_6:
      return ui::DomCode::DIGIT6;
    case ARKUI_KEYCODE_7:
      return ui::DomCode::DIGIT7;
    case ARKUI_KEYCODE_8:
      return ui::DomCode::DIGIT8;
    case ARKUI_KEYCODE_9:
      return ui::DomCode::DIGIT9;
    case ARKUI_KEYCODE_A:
      return ui::DomCode::US_A;
    case ARKUI_KEYCODE_B:
      return ui::DomCode::US_B;
    case ARKUI_KEYCODE_C:
      return ui::DomCode::US_C;
    case ARKUI_KEYCODE_D:
      return ui::DomCode::US_D;
    case ARKUI_KEYCODE_E:
      return ui::DomCode::US_E;
    case ARKUI_KEYCODE_F:
      return ui::DomCode::US_F;
    case ARKUI_KEYCODE_G:
      return ui::DomCode::US_G;
    case ARKUI_KEYCODE_H:
      return ui::DomCode::US_H;
    case ARKUI_KEYCODE_I:
      return ui::DomCode::US_I;
    case ARKUI_KEYCODE_J:
      return ui::DomCode::US_J;
    case ARKUI_KEYCODE_K:
      return ui::DomCode::US_K;
    case ARKUI_KEYCODE_L:
      return ui::DomCode::US_L;
    case ARKUI_KEYCODE_M:
      return ui::DomCode::US_M;
    case ARKUI_KEYCODE_N:
      return ui::DomCode::US_N;
    case ARKUI_KEYCODE_O:
      return ui::DomCode::US_O;
    case ARKUI_KEYCODE_P:
      return ui::DomCode::US_P;
    case ARKUI_KEYCODE_Q:
      return ui::DomCode::US_Q;
    case ARKUI_KEYCODE_R:
      return ui::DomCode::US_R;
    case ARKUI_KEYCODE_S:
      return ui::DomCode::US_S;
    case ARKUI_KEYCODE_T:
      return ui::DomCode::US_T;
    case ARKUI_KEYCODE_U:
      return ui::DomCode::US_U;
    case ARKUI_KEYCODE_V:
      return ui::DomCode::US_V;
    case ARKUI_KEYCODE_W:
      return ui::DomCode::US_W;
    case ARKUI_KEYCODE_X:
      return ui::DomCode::US_X;
    case ARKUI_KEYCODE_Y:
      return ui::DomCode::US_Y;
    case ARKUI_KEYCODE_Z:
      return ui::DomCode::US_Z;
    case ARKUI_KEYCODE_F1:
      return ui::DomCode::F1;
    case ARKUI_KEYCODE_F2:
      return ui::DomCode::F2;
    case ARKUI_KEYCODE_F3:
      return ui::DomCode::F3;
    case ARKUI_KEYCODE_F4:
      return ui::DomCode::F4;
    case ARKUI_KEYCODE_F5:
      return ui::DomCode::F5;
    case ARKUI_KEYCODE_F6:
      return ui::DomCode::F6;
    case ARKUI_KEYCODE_F7:
      return ui::DomCode::F7;
    case ARKUI_KEYCODE_F8:
      return ui::DomCode::F8;
    case ARKUI_KEYCODE_F9:
      return ui::DomCode::F9;
    case ARKUI_KEYCODE_F10:
      return ui::DomCode::F10;
    case ARKUI_KEYCODE_F11:
      return ui::DomCode::F11;
    case ARKUI_KEYCODE_F12:
      return ui::DomCode::F12;
    case ARKUI_KEYCODE_NUMPAD_0:
      return ui::DomCode::NUMPAD0;
    case ARKUI_KEYCODE_NUMPAD_1:
      return ui::DomCode::NUMPAD1;
    case ARKUI_KEYCODE_NUMPAD_2:
      return ui::DomCode::NUMPAD2;
    case ARKUI_KEYCODE_NUMPAD_3:
      return ui::DomCode::NUMPAD3;
    case ARKUI_KEYCODE_NUMPAD_4:
      return ui::DomCode::NUMPAD4;
    case ARKUI_KEYCODE_NUMPAD_5:
      return ui::DomCode::NUMPAD5;
    case ARKUI_KEYCODE_NUMPAD_6:
      return ui::DomCode::NUMPAD6;
    case ARKUI_KEYCODE_NUMPAD_7:
      return ui::DomCode::NUMPAD7;
    case ARKUI_KEYCODE_NUMPAD_8:
      return ui::DomCode::NUMPAD8;
    case ARKUI_KEYCODE_NUMPAD_9:
      return ui::DomCode::NUMPAD9;
    case ARKUI_KEYCODE_DPAD_UP:
      return ui::DomCode::ARROW_UP;
    case ARKUI_KEYCODE_DPAD_DOWN:
      return ui::DomCode::ARROW_DOWN;
    case ARKUI_KEYCODE_DPAD_LEFT:
      return ui::DomCode::ARROW_LEFT;
    case ARKUI_KEYCODE_DPAD_RIGHT:
      return ui::DomCode::ARROW_RIGHT;
    case ARKUI_KEYCODE_DPAD_CENTER:
    case ARKUI_KEYCODE_ENTER:
      return ui::DomCode::ENTER;
    case ARKUI_KEYCODE_NUMPAD_ENTER:
      return ui::DomCode::NUMPAD_ENTER;
    case ARKUI_KEYCODE_TAB:
      return ui::DomCode::TAB;
    case ARKUI_KEYCODE_SPACE:
      return ui::DomCode::SPACE;
    case ARKUI_KEYCODE_DEL:
      return ui::DomCode::BACKSPACE;
    case ARKUI_KEYCODE_FORWARD_DEL:
      return ui::DomCode::DEL;
    case ARKUI_KEYCODE_ESCAPE:
      return ui::DomCode::ESCAPE;
    case ARKUI_KEYCODE_PAGE_UP:
      return ui::DomCode::PAGE_UP;
    case ARKUI_KEYCODE_PAGE_DOWN:
      return ui::DomCode::PAGE_DOWN;
    case ARKUI_KEYCODE_MOVE_HOME:
      return ui::DomCode::HOME;
    case ARKUI_KEYCODE_MOVE_END:
      return ui::DomCode::END;
    case ARKUI_KEYCODE_INSERT:
      return ui::DomCode::INSERT;
    case ARKUI_KEYCODE_SHIFT_LEFT:
      return ui::DomCode::SHIFT_LEFT;
    case ARKUI_KEYCODE_SHIFT_RIGHT:
      return ui::DomCode::SHIFT_RIGHT;
    case ARKUI_KEYCODE_CTRL_LEFT:
      return ui::DomCode::CONTROL_LEFT;
    case ARKUI_KEYCODE_CTRL_RIGHT:
      return ui::DomCode::CONTROL_RIGHT;
    case ARKUI_KEYCODE_ALT_LEFT:
      return ui::DomCode::ALT_LEFT;
    case ARKUI_KEYCODE_ALT_RIGHT:
      return ui::DomCode::ALT_RIGHT;
    case ARKUI_KEYCODE_META_LEFT:
      return ui::DomCode::META_LEFT;
    case ARKUI_KEYCODE_META_RIGHT:
      return ui::DomCode::META_RIGHT;
    case ARKUI_KEYCODE_CAPS_LOCK:
      return ui::DomCode::CAPS_LOCK;
    case ARKUI_KEYCODE_SCROLL_LOCK:
      return ui::DomCode::SCROLL_LOCK;
    case ARKUI_KEYCODE_NUM_LOCK:
      return ui::DomCode::NUM_LOCK;
    case ARKUI_KEYCODE_NUMPAD_DIVIDE:
      return ui::DomCode::NUMPAD_DIVIDE;
    case ARKUI_KEYCODE_NUMPAD_MULTIPLY:
      return ui::DomCode::NUMPAD_MULTIPLY;
    case ARKUI_KEYCODE_NUMPAD_SUBTRACT:
      return ui::DomCode::NUMPAD_SUBTRACT;
    case ARKUI_KEYCODE_NUMPAD_ADD:
      return ui::DomCode::NUMPAD_ADD;
    case ARKUI_KEYCODE_NUMPAD_DOT:
      return ui::DomCode::NUMPAD_DECIMAL;
    case ARKUI_KEYCODE_NUMPAD_EQUALS:
      return ui::DomCode::NUMPAD_EQUAL;
    case ARKUI_KEYCODE_MENU:
      return ui::DomCode::CONTEXT_MENU;
    case ARKUI_KEYCODE_SYSRQ:
      return ui::DomCode::PRINT_SCREEN;
    case ARKUI_KEYCODE_BREAK:
      return ui::DomCode::PAUSE;
    case 10:  // OHOS KEYCODE_MEDIA_PLAY_PAUSE
    case ARKUI_KEYCODE_MEDIA_PLAY:
    case ARKUI_KEYCODE_MEDIA_PAUSE:
      return ui::DomCode::MEDIA_PLAY_PAUSE;
    case 11:  // OHOS KEYCODE_MEDIA_STOP
      return ui::DomCode::MEDIA_STOP;
    case 12:  // OHOS KEYCODE_MEDIA_NEXT
      return ui::DomCode::MEDIA_TRACK_NEXT;
    case 13:  // OHOS KEYCODE_MEDIA_PREVIOUS
      return ui::DomCode::MEDIA_TRACK_PREVIOUS;
    case ARKUI_KEYCODE_VOLUME_UP:
      return ui::DomCode::VOLUME_UP;
    case ARKUI_KEYCODE_VOLUME_DOWN:
      return ui::DomCode::VOLUME_DOWN;
    case ARKUI_KEYCODE_VOLUME_MUTE:
    case ARKUI_KEYCODE_MUTE:
      return ui::DomCode::VOLUME_MUTE;
    case ARKUI_KEYCODE_COMMA:
      return ui::DomCode::COMMA;
    case ARKUI_KEYCODE_PERIOD:
      return ui::DomCode::PERIOD;
    case ARKUI_KEYCODE_MINUS:
      return ui::DomCode::MINUS;
    case ARKUI_KEYCODE_EQUALS:
    case ARKUI_KEYCODE_PLUS:
      return ui::DomCode::EQUAL;
    case ARKUI_KEYCODE_SEMICOLON:
      return ui::DomCode::SEMICOLON;
    case ARKUI_KEYCODE_SLASH:
      return ui::DomCode::SLASH;
    case ARKUI_KEYCODE_GRAVE:
      return ui::DomCode::BACKQUOTE;
    case ARKUI_KEYCODE_LEFT_BRACKET:
      return ui::DomCode::BRACKET_LEFT;
    case ARKUI_KEYCODE_BACKSLASH:
      return ui::DomCode::BACKSLASH;
    case ARKUI_KEYCODE_RIGHT_BRACKET:
      return ui::DomCode::BRACKET_RIGHT;
    case ARKUI_KEYCODE_APOSTROPHE:
      return ui::DomCode::QUOTE;
    default:
      return ui::DomCode::NONE;
  }
}

bool IsSystemHardwareKey(int raw_key_code) {
  switch (raw_key_code) {
    case 1:  // OHOS KEYCODE_HOME
    case 2:  // OHOS KEYCODE_BACK — bubble to ArkUI onBackPress()
    case ARKUI_KEYCODE_VOLUME_UP:
    case ARKUI_KEYCODE_VOLUME_DOWN:
    case ARKUI_KEYCODE_POWER:
    case ARKUI_KEYCODE_VOLUME_MUTE:
    case ARKUI_KEYCODE_MUTE:
    case ARKUI_KEYCODE_BRIGHTNESS_UP:
    case ARKUI_KEYCODE_BRIGHTNESS_DOWN:
      return true;
    default:
      return false;
  }
}

ui::EventPointerType ToTouchPointerType(int tool_type) {
  switch (tool_type) {
    case 2:  // OH_NATIVEXCOMPONENT_TOOL_TYPE_PEN
    case 4:  // OH_NATIVEXCOMPONENT_TOOL_TYPE_BRUSH
    case 5:  // OH_NATIVEXCOMPONENT_TOOL_TYPE_PENCIL
    case 6:  // OH_NATIVEXCOMPONENT_TOOL_TYPE_AIRBRUSH
      return ui::EventPointerType::kPen;
    case 3:  // OH_NATIVEXCOMPONENT_TOOL_TYPE_RUBBER
      return ui::EventPointerType::kEraser;
    default:
      return ui::EventPointerType::kTouch;
  }
}

bool IsStylusPointerType(ui::EventPointerType pointer_type) {
  return pointer_type == ui::EventPointerType::kPen ||
         pointer_type == ui::EventPointerType::kEraser;
}

float ResolveTouchRadiusPx(ui::EventPointerType pointer_type, float density) {
  const float scale = density > 0.0f ? density : 1.0f;
  const float radius_dip =
      IsStylusPointerType(pointer_type) ? kDefaultStylusRadiusDip
                                        : kDefaultTouchRadiusDip;
  return radius_dip * scale;
}

float ResolveTouchForce(ui::EventPointerType pointer_type, float raw_force) {
  if (raw_force > 0.0f && std::isfinite(raw_force)) {
    return std::clamp(raw_force, 0.0f, 1.0f);
  }
  return IsStylusPointerType(pointer_type) ? kDefaultStylusForce
                                           : kDefaultTouchForce;
}

int ApplyOsModifierMask(int flags, uint64_t mod_mask) {
  flags &= ~(ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN | ui::EF_ALT_DOWN);
  if (mod_mask & (1ull << 0)) {
    flags |= ui::EF_CONTROL_DOWN;
  }
  if (mod_mask & (1ull << 1)) {
    flags |= ui::EF_SHIFT_DOWN;
  }
  if (mod_mask & (1ull << 2)) {
    flags |= ui::EF_ALT_DOWN;
  }
  return flags;
}

int ModifierFlagForKey(ui::KeyboardCode key_code) {
  switch (key_code) {
    case ui::VKEY_LSHIFT:
    case ui::VKEY_RSHIFT:
      return ui::EF_SHIFT_DOWN;
    case ui::VKEY_LCONTROL:
    case ui::VKEY_RCONTROL:
      return ui::EF_CONTROL_DOWN;
    case ui::VKEY_LMENU:
    case ui::VKEY_RMENU:
      return ui::EF_ALT_DOWN;
    case ui::VKEY_LWIN:
    case ui::VKEY_RWIN:
      return ui::EF_COMMAND_DOWN;
    default:
      return 0;
  }
}

}  // namespace

OhosAuraInputRouter::OhosAuraInputRouter(std::string component_id)
    : component_id_(std::move(component_id)) {}

OhosAuraInputRouter::~OhosAuraInputRouter() = default;

void OhosAuraInputRouter::SetFocused(bool focused) {
  focused_ = focused;
  if (!focused) {
    ResetPointerState();
  }
}

void OhosAuraInputRouter::ResetPointerState() {
  event_flags_ = 0;
  mouse_button_flags_ = 0;
  pinch_active_ = false;
  last_pinch_scale_ = 1.0;
  touchpad_scroll_active_ = false;
  last_touchpad_scroll_time_ = base::TimeTicks();
  touchpad_velocity_x_ = 0.0f;
  touchpad_velocity_y_ = 0.0f;
  last_pointer_type_.clear();
  last_pointer_dispatch_source_.clear();
  last_pointer_action_ = -1;
  last_pointer_id_ = -1;
  last_pointer_button_ = -1;
  last_pointer_time_ = base::TimeTicks();
  last_pointer_root_x_ = 0.0;
  last_pointer_root_y_ = 0.0;
  last_mouse_event_flags_ = 0;
  last_mouse_changed_button_flags_ = 0;
  last_dispatched_event_type_ = 0;
  recent_pointer_events_.clear();
  recent_key_events_.clear();
  pressed_raw_key_codes_.clear();
  const gfx::AcceleratedWidget widget = GetBoundWidget();
  if (component_id_.empty() || widget != gfx::kNullAcceleratedWidget) {
    ui::OhosEventSource::ResetPointerCaptures(widget);
  }
}

gfx::AcceleratedWidget OhosAuraInputRouter::GetBoundWidget() const {
  if (component_id_.empty()) {
    return gfx::kNullAcceleratedWidget;
  }
  return ui::GetOhosAcceleratedWidgetForNativeSurface(component_id_);
}

base::TimeTicks OhosAuraInputRouter::NormalizeOhosTimestamp(
    int64_t timestamp_ns,
    bool clamp_monotonic_touch) {
  const base::TimeTicks now = base::TimeTicks::Now();
  base::TimeTicks candidate = now;
  if (timestamp_ns > 0) {
    const base::TimeTicks raw =
        base::TimeTicks() + base::Nanoseconds(timestamp_ns);
    if (raw >= now - kMaxEventClockSkew && raw <= now + kMaxEventClockSkew) {
      has_clock_offset_ = false;
      candidate = raw;
    } else {
      bool mapped = false;
      if (std::optional<base::TimeDelta> boot_offset =
              ReadBoottimeMinusMonotonic()) {
        const base::TimeTicks from_boot = raw - *boot_offset;
        if (from_boot >= now - kMaxEventClockSkew &&
            from_boot <= now + kMaxEventClockSkew) {
          has_clock_offset_ = false;
          candidate = from_boot;
          mapped = true;
        }
      }
      if (!mapped) {
        if (has_clock_offset_) {
          const base::TimeTicks shifted = raw - clock_offset_;
          if (shifted >= now - kMaxEventClockSkew &&
              shifted <= now + kMaxEventClockSkew) {
            candidate = shifted;
            mapped = true;
          }
        }
        if (!mapped) {
          clock_offset_ = raw - now;
          has_clock_offset_ = true;
          candidate = now;
        }
      }
    }
  }
  if (clamp_monotonic_touch && !last_touch_timestamp_.is_null() &&
      candidate < last_touch_timestamp_ &&
      (last_touch_timestamp_ - candidate) <= kMaxEventClockSkew) {
    candidate = last_touch_timestamp_;
  }
  last_event_timestamp_ = candidate;
  return candidate;
}

bool OhosAuraInputRouter::IsDuplicatePointerEvent(
    const std::string& pointer_type,
    const std::string& dispatch_source,
    int action,
    int pointer_id,
    int button,
    double x,
    double y) {
  // Only discrete mouse press/release/cancel events can duplicate across
  // native XComponent and ArkUI listeners. Skip TimeTicks::Now(), deque
  // pruning, and string copies on high-frequency touch/mouse-move/wheel/hover
  // streams so they neither allocate nor pollute last_pointer_* state.
  const bool discrete_mouse_event =
      pointer_type == "mouse" && (action == 0 || action == 1 || action == 13);
  if (!discrete_mouse_event) {
    return false;
  }

  const base::TimeTicks now = base::TimeTicks::Now();
  const bool same_event =
      pointer_type == last_pointer_type_ && action == last_pointer_action_ &&
      pointer_id == last_pointer_id_ &&
      MouseButtonsMatch(action, button, last_pointer_button_);
  const base::TimeDelta elapsed = last_pointer_time_.is_null()
                                      ? base::TimeDelta::Max()
                                      : now - last_pointer_time_;
  const bool same_source_duplicate =
      same_event && dispatch_source == last_pointer_dispatch_source_ &&
      elapsed <= kSameSourceDuplicateEventWindow &&
      std::abs(x - last_pointer_x_) <= 1.0 &&
      std::abs(y - last_pointer_y_) <= 1.0;
  while (!recent_pointer_events_.empty() &&
         now - recent_pointer_events_.front().time >
             kCrossSourceDuplicateEventWindow) {
    recent_pointer_events_.pop_front();
  }

  bool cross_source_duplicate = false;
  if (!same_source_duplicate && dispatch_source != "unknown") {
    for (auto record = recent_pointer_events_.rbegin();
         record != recent_pointer_events_.rend(); ++record) {
      if (record->matched || record->dispatch_source == dispatch_source ||
          record->dispatch_source == "unknown" ||
          record->pointer_type != pointer_type || record->action != action ||
          record->pointer_id != pointer_id ||
          !MouseButtonsMatch(action, record->button, button) ||
          std::abs(record->x - x) > kCrossSourcePointerSlop ||
          std::abs(record->y - y) > kCrossSourcePointerSlop) {
        continue;
      }
      record->matched = true;
      cross_source_duplicate = true;
      break;
    }
    recent_pointer_events_.push_back({.pointer_type = pointer_type,
                                      .dispatch_source = dispatch_source,
                                      .action = action,
                                      .pointer_id = pointer_id,
                                      .button = button,
                                      .x = x,
                                      .y = y,
                                      .time = now,
                                      .matched = cross_source_duplicate});
  }

  const bool duplicate = same_source_duplicate || cross_source_duplicate;
  last_pointer_type_ = pointer_type;
  last_pointer_dispatch_source_ = dispatch_source;
  last_pointer_action_ = action;
  last_pointer_id_ = pointer_id;
  last_pointer_button_ = button;
  last_pointer_x_ = x;
  last_pointer_y_ = y;
  last_pointer_time_ = now;
  if (duplicate) {
    ++suppressed_pointer_events_;
    WVLOG_W(
        "Aura mouse duplicate source=%{public}s action=%{public}d "
        "button=%{public}d x=%{public}.1f y=%{public}.1f "
        "sameSource=%{public}d crossSource=%{public}d",
        dispatch_source.c_str(), action, button, x, y, same_source_duplicate,
        cross_source_duplicate);
  }
  return duplicate;
}

bool OhosAuraInputRouter::IsDuplicateKeyEvent(
    const std::string& dispatch_source,
    int action,
    int key_code,
    bool has_text,
    bool* recovered_text) {
  if (recovered_text) {
    *recovered_text = false;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  while (!recent_key_events_.empty() && now - recent_key_events_.front().time >
                                            kCrossSourceDuplicateEventWindow) {
    recent_key_events_.pop_front();
  }

  bool duplicate = false;
  if (dispatch_source != "unknown") {
    for (auto record = recent_key_events_.rbegin();
         record != recent_key_events_.rend(); ++record) {
      if (record->matched || record->dispatch_source == dispatch_source ||
          record->dispatch_source == "unknown" || record->action != action ||
          record->key_code != key_code) {
        continue;
      }
      record->matched = true;
      duplicate = true;
      if (recovered_text && has_text && !record->had_text) {
        *recovered_text = true;
      }
      break;
    }
    recent_key_events_.push_back({.dispatch_source = dispatch_source,
                                  .action = action,
                                  .key_code = key_code,
                                  .time = now,
                                  .matched = duplicate,
                                  .had_text = has_text});
  }
  if (duplicate) {
    ++suppressed_key_events_;
  }
  return duplicate;
}

void OhosAuraInputRouter::SetHasNativeAxisCallback(bool enabled) {
  has_native_axis_callback_ = enabled;
}

void OhosAuraInputRouter::DispatchNativeTouchEvent(
    const OhosNativeTouchEvent& event) {
  const std::optional<ui::EventType> event_type =
      ToTouchEventType(event.action);
  if (!event_type) {
    return;
  }

  if (event.action == 0) {
    if (!focused_) {
      WVLOG_I("Aura input router regained focus from native touch press");
    }
    focused_ = true;
  }

  const std::optional<ui::OhosNativeSurface> surface =
      ResolvePointerSurface(component_id_);
  const float density = ResolvePointerDensity(surface);
  const gfx::PointF location(event.x, event.y);
  gfx::PointF root_location(event.root_x, event.root_y);
  if (event.root_window_relative && surface) {
    root_location.Offset(surface->bounds.x(), surface->bounds.y());
  }
  ui::UpdateOhosCursorScreenPoint(gfx::ToRoundedPoint(root_location));
  last_pointer_x_ = event.x;
  last_pointer_y_ = event.y;
  last_pointer_root_x_ = root_location.x();
  last_pointer_root_y_ = root_location.y();
  last_touch_timestamp_ =
      NormalizeOhosTimestamp(event.timestamp_ns, /*clamp_monotonic_touch=*/true);
  const ui::EventPointerType pointer_type = ToTouchPointerType(event.tool_type);
  const float radius_px = ResolveTouchRadiusPx(pointer_type, density);
  const float force = ResolveTouchForce(pointer_type, event.force);
  last_touch_radius_x_ = radius_px;
  last_touch_force_ = force;
  last_touch_pointer_type_ = static_cast<int>(pointer_type);
  ui::PointerDetails details(pointer_type, event.pointer_id, radius_px,
                             radius_px, force);
  details.tilt_x = event.tilt_x;
  details.tilt_y = event.tilt_y;
  auto touch_event = std::make_unique<ui::TouchEvent>(
      *event_type, location, root_location, last_touch_timestamp_, details);
  const gfx::AcceleratedWidget target_widget =
      event.target_widget != gfx::kNullAcceleratedWidget ? event.target_widget
                                                         : GetBoundWidget();
  if (!ui::OhosEventSource::PostEvent(std::move(touch_event), target_widget,
                                      /*allow_coalesce=*/!event.is_historical)) {
    WVLOG_W(
        "Aura input router could not post native touch event action=%{public}d "
        "id=%{public}d",
        event.action, event.pointer_id);
  }
}

void OhosAuraInputRouter::DispatchPointerEvent(const std::string& event_json) {
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(event_json, base::JSON_PARSE_RFC);
  if (!event) {
    return;
  }

  std::optional<int> action = event->FindInt("action");
  std::optional<double> x = FindNumber(*event, "x");
  std::optional<double> y = FindNumber(*event, "y");
  const std::string* pointer_type = event->FindString("pointerType");
  if (!action || !x || !y || !pointer_type) {
    return;
  }

  const int pointer_id = event->FindInt("pointerId").value_or(0);
  const int button = event->FindInt("button").value_or(-1);
  const std::string* dispatch_source_value =
      event->FindString("dispatchSource");
  const std::string dispatch_source =
      dispatch_source_value ? *dispatch_source_value : "unknown";
  if (has_native_axis_callback_ && *pointer_type == "wheel" &&
      dispatch_source == "arkui") {
    return;
  }
  const bool physical_pixels =
      event->FindBool("physicalPixels").value_or(false);
  const int target_widget_value = event->FindInt("targetWidget").value_or(0);
  const gfx::AcceleratedWidget target_widget =
      target_widget_value > 0
          ? static_cast<gfx::AcceleratedWidget>(target_widget_value)
          : GetBoundWidget();
  if (std::optional<double> mod_states = FindNumber(*event, "modifierStates")) {
    event_flags_ =
        ApplyOsModifierMask(event_flags_, static_cast<uint64_t>(*mod_states));
  }
  const std::optional<ui::OhosNativeSurface> pointer_surface =
      ResolvePointerSurface(component_id_);
  const float density = ResolvePointerDensity(pointer_surface);
  const double coordinate_scale =
      !physical_pixels && density > 0.0f ? density : 1.0f;
  const double physical_x = *x * coordinate_scale;
  const double physical_y = *y * coordinate_scale;
  if (IsDuplicatePointerEvent(*pointer_type, dispatch_source, *action,
                              pointer_id, button, physical_x, physical_y)) {
    return;
  }

  if (*action == 0 && (*pointer_type == "mouse" || *pointer_type == "touch")) {
    if (!focused_) {
      WVLOG_I("Aura input router regained focus from pointer press");
    }
    focused_ = true;
  }

  const bool use_last_pointer =
      event->FindBool("useLastPointer").value_or(false);
  const gfx::PointF location =
      use_last_pointer
          ? gfx::PointF(static_cast<float>(last_pointer_x_),
                        static_cast<float>(last_pointer_y_))
          : gfx::PointF(static_cast<float>(physical_x),
                        static_cast<float>(physical_y));
  const gfx::PointF root_location =
      use_last_pointer
          ? gfx::PointF(static_cast<float>(last_pointer_root_x_),
                        static_cast<float>(last_pointer_root_y_))
          : ToRootLocation(*event, location, density, physical_pixels,
                           pointer_surface);
  if (!use_last_pointer) {
    last_pointer_x_ = location.x();
    last_pointer_y_ = location.y();
    last_pointer_root_x_ = root_location.x();
    last_pointer_root_y_ = root_location.y();
  }
  if (*pointer_type == "mouse" && (*action == 0 || *action == 1)) {
    WVLOG_W(
        "Aura mouse route source=%{public}s action=%{public}d "
        "button=%{public}d x=%{public}.1f y=%{public}.1f "
        "rootX=%{public}.1f rootY=%{public}.1f flags=%{public}d",
        dispatch_source.c_str(), *action, button, physical_x, physical_y,
        root_location.x(), root_location.y(), mouse_button_flags_);
  }
  const int64_t raw_timestamp_ns = ExtractEventTimestampNs(*event).value_or(0);
  if (*pointer_type == "touch") {
    std::optional<ui::EventType> event_type = ToTouchEventType(*action);
    if (!event_type) {
      return;
    }
    ui::UpdateOhosCursorScreenPoint(gfx::ToRoundedPoint(root_location));
    last_touch_timestamp_ =
        NormalizeOhosTimestamp(raw_timestamp_ns, /*clamp_monotonic_touch=*/true);
    const int source_tool = event->FindInt("sourceTool").value_or(0);
    const ui::EventPointerType touch_pointer_type =
        ToTouchPointerType(source_tool);
    const float radius_px = ResolveTouchRadiusPx(touch_pointer_type, density);
    const float force = ResolveTouchForce(touch_pointer_type, 0.0f);
    last_touch_radius_x_ = radius_px;
    last_touch_force_ = force;
    last_touch_pointer_type_ = static_cast<int>(touch_pointer_type);
    auto touch_event = std::make_unique<ui::TouchEvent>(
        *event_type, location, root_location, last_touch_timestamp_,
        ui::PointerDetails(touch_pointer_type, pointer_id, radius_px, radius_px,
                           force));
    if (!ui::OhosEventSource::PostEvent(std::move(touch_event),
                                        target_widget)) {
      WVLOG_W(
          "Aura input router could not post touch event action=%{public}d "
          "id=%{public}d",
          *action, pointer_id);
    }
    return;
  }

  if (*pointer_type == "wheel") {
    ui::SetOhosMousePointerActive(true);
    const int axis_action = event->FindInt("axisAction").value_or(*action);
    const int axis_tool_type = event->FindInt("toolType").value_or(0);
    const std::optional<bool> has_pinch_axis = event->FindBool("hasPinchAxis");
    const double pinch_scale = FindNumber(*event, "pinchScale").value_or(0.0);
    const std::optional<double> delta_x = FindNumber(*event, "deltaX");
    const std::optional<double> delta_y = FindNumber(*event, "deltaY");
    const bool has_scroll_delta =
        (delta_x && *delta_x != 0.0) || (delta_y && *delta_y != 0.0);
    const base::TimeTicks event_time =
        NormalizeOhosTimestamp(raw_timestamp_ns);
    const bool is_pinch_event =
        has_pinch_axis.has_value()
            ? (*has_pinch_axis ||
               (pinch_active_ && (axis_action == 3 || axis_action == 4)))
            : ((pinch_scale > 0.0 &&
                (pinch_active_ || std::abs(pinch_scale - 1.0) > 1e-4 ||
                 !has_scroll_delta)) ||
               (pinch_active_ && (axis_action == 3 || axis_action == 4)));
    if (is_pinch_event) {
      ui::UpdateOhosCursorScreenPoint(gfx::ToRoundedPoint(root_location));
      if (!pinch_active_ || axis_action == 1) {
        ui::GestureEventDetails begin_details(ui::EventType::kGesturePinchBegin);
        begin_details.set_device_type(ui::GestureDeviceType::DEVICE_TOUCHPAD);
        auto begin_event = std::make_unique<ui::GestureEvent>(
            location.x(), location.y(), event_flags_, event_time,
            begin_details);
        begin_event->set_root_location_f(root_location);
        ui::OhosEventSource::PostEvent(std::move(begin_event), target_widget);
        pinch_active_ = true;
        last_pinch_scale_ = pinch_scale > 0.0 ? pinch_scale : 1.0;
      }
      if (axis_action == 3 || axis_action == 4) {
        // Emit any final scale delta carried on ACTION_END before ending the
        // pinch gesture so quick pinches do not lose their terminal step.
        if (pinch_scale > 0.0 && last_pinch_scale_ > 0.0 &&
            std::abs(pinch_scale - last_pinch_scale_) > 1e-4) {
          const float final_step =
              static_cast<float>(pinch_scale / last_pinch_scale_);
          ui::GestureEventDetails final_update_details(
              ui::EventType::kGesturePinchUpdate);
          final_update_details.set_device_type(
              ui::GestureDeviceType::DEVICE_TOUCHPAD);
          final_update_details.set_scale(final_step);
          auto final_update_event = std::make_unique<ui::GestureEvent>(
              location.x(), location.y(), event_flags_, event_time,
              final_update_details);
          final_update_event->set_root_location_f(root_location);
          ui::OhosEventSource::PostEvent(std::move(final_update_event),
                                         target_widget);
        }
        ui::GestureEventDetails end_details(ui::EventType::kGesturePinchEnd);
        end_details.set_device_type(ui::GestureDeviceType::DEVICE_TOUCHPAD);
        auto end_event = std::make_unique<ui::GestureEvent>(
            location.x(), location.y(), event_flags_, event_time, end_details);
        end_event->set_root_location_f(root_location);
        ui::OhosEventSource::PostEvent(std::move(end_event), target_widget);
        pinch_active_ = false;
        last_pinch_scale_ = 1.0;
      } else if (pinch_scale > 0.0 && axis_action != 1) {
        const float step =
            last_pinch_scale_ > 0.0
                ? static_cast<float>(pinch_scale / last_pinch_scale_)
                : 1.0f;
        last_pinch_scale_ = pinch_scale;
        ui::GestureEventDetails update_details(
            ui::EventType::kGesturePinchUpdate);
        update_details.set_device_type(ui::GestureDeviceType::DEVICE_TOUCHPAD);
        update_details.set_scale(step);
        auto update_event = std::make_unique<ui::GestureEvent>(
            location.x(), location.y(), event_flags_, event_time,
            update_details);
        update_event->set_root_location_f(root_location);
        ui::OhosEventSource::PostEvent(std::move(update_event), target_widget);
      }
      return;
    }

    // Touchpad two-finger scroll (UI_INPUT_EVENT_TOOL_TYPE_TOUCHPAD == 4):
    // HarmonyOS reports per-frame pixel deltas directly. Dispatch as
    // ui::ScrollEvent to preserve sub-pixel precision and synthesize a native
    // kScrollFlingStart inertial coast on lift.
    constexpr int kOhosToolTypeTouchpad = 4;
    if (axis_tool_type == kOhosToolTypeTouchpad) {
      const float scroll_dx = static_cast<float>(delta_x.value_or(0.0));
      const float scroll_dy = static_cast<float>(delta_y.value_or(0.0));
      const int scroll_flags = event_flags_ | mouse_button_flags_;
      ui::UpdateOhosCursorScreenPoint(gfx::ToRoundedPoint(root_location));
      if (axis_action == 1) {
        ui::OhosEventSource::PostEvent(
            std::make_unique<ui::ScrollEvent>(
                ui::EventType::kScrollFlingCancel, location, root_location,
                event_time, scroll_flags, 0.0f, 0.0f, 0.0f, 0.0f,
                /*finger_count=*/2),
            target_widget);
        touchpad_scroll_active_ = true;
        touchpad_velocity_x_ = 0.0f;
        touchpad_velocity_y_ = 0.0f;
        last_touchpad_scroll_time_ = event_time;
        if (has_scroll_delta) {
          ui::OhosEventSource::PostEvent(
              std::make_unique<ui::ScrollEvent>(
                  ui::EventType::kScroll, location, root_location, event_time,
                  scroll_flags, scroll_dx, scroll_dy, scroll_dx, scroll_dy,
                  /*finger_count=*/2, ui::EventMomentumPhase::NONE,
                  ui::ScrollEventPhase::kBegan),
              target_widget);
        }
        return;
      }
      if (axis_action == 3 || axis_action == 4) {
        if (!touchpad_scroll_active_) {
          return;
        }
        if (has_scroll_delta) {
          const double dt_s =
              (event_time - last_touchpad_scroll_time_).InSecondsF();
          if (dt_s >= 0.001 && dt_s <= 0.1) {
            constexpr float kMaxFlingVelocity = 12000.0f;
            const float inst_vx = std::clamp(
                static_cast<float>(scroll_dx / dt_s), -kMaxFlingVelocity,
                kMaxFlingVelocity);
            const float inst_vy = std::clamp(
                static_cast<float>(scroll_dy / dt_s), -kMaxFlingVelocity,
                kMaxFlingVelocity);
            touchpad_velocity_x_ = 0.6f * inst_vx + 0.4f * touchpad_velocity_x_;
            touchpad_velocity_y_ = 0.6f * inst_vy + 0.4f * touchpad_velocity_y_;
            last_touchpad_scroll_time_ = event_time;
          }
          ui::OhosEventSource::PostEvent(
              std::make_unique<ui::ScrollEvent>(
                  ui::EventType::kScroll, location, root_location, event_time,
                  scroll_flags, scroll_dx, scroll_dy, scroll_dx, scroll_dy,
                  /*finger_count=*/2, ui::EventMomentumPhase::NONE,
                  ui::ScrollEventPhase::kUpdate),
              target_widget);
        }
        const float speed =
            std::hypot(touchpad_velocity_x_, touchpad_velocity_y_);
        const bool recent_motion =
            (event_time - last_touchpad_scroll_time_) <= base::Milliseconds(80);
        if (axis_action == 3 && speed >= 50.0f && recent_motion) {
          ui::OhosEventSource::PostEvent(
              std::make_unique<ui::ScrollEvent>(
                  ui::EventType::kScrollFlingStart, location, root_location,
                  event_time, scroll_flags, touchpad_velocity_x_,
                  touchpad_velocity_y_, touchpad_velocity_x_,
                  touchpad_velocity_y_, /*finger_count=*/2,
                  ui::EventMomentumPhase::BEGAN, ui::ScrollEventPhase::kNone),
              target_widget);
        } else {
          ui::OhosEventSource::PostEvent(
              std::make_unique<ui::ScrollEvent>(
                  ui::EventType::kScroll, location, root_location, event_time,
                  scroll_flags, 0.0f, 0.0f, 0.0f, 0.0f, /*finger_count=*/2,
                  ui::EventMomentumPhase::NONE, ui::ScrollEventPhase::kEnd),
              target_widget);
        }
        touchpad_scroll_active_ = false;
        touchpad_velocity_x_ = 0.0f;
        touchpad_velocity_y_ = 0.0f;
        return;
      }
      if (!has_scroll_delta) {
        return;
      }
      ui::ScrollEventPhase scroll_phase = ui::ScrollEventPhase::kUpdate;
      if (!touchpad_scroll_active_) {
        ui::OhosEventSource::PostEvent(
            std::make_unique<ui::ScrollEvent>(
                ui::EventType::kScrollFlingCancel, location, root_location,
                event_time, scroll_flags, 0.0f, 0.0f, 0.0f, 0.0f,
                /*finger_count=*/2),
            target_widget);
        touchpad_scroll_active_ = true;
        touchpad_velocity_x_ = 0.0f;
        touchpad_velocity_y_ = 0.0f;
        scroll_phase = ui::ScrollEventPhase::kBegan;
      } else {
        const double dt_s =
            (event_time - last_touchpad_scroll_time_).InSecondsF();
        if (dt_s >= 0.001 && dt_s <= 0.1) {
          constexpr float kMaxFlingVelocity = 12000.0f;
          const float inst_vx = std::clamp(
              static_cast<float>(scroll_dx / dt_s), -kMaxFlingVelocity,
              kMaxFlingVelocity);
          const float inst_vy = std::clamp(
              static_cast<float>(scroll_dy / dt_s), -kMaxFlingVelocity,
              kMaxFlingVelocity);
          touchpad_velocity_x_ = 0.6f * inst_vx + 0.4f * touchpad_velocity_x_;
          touchpad_velocity_y_ = 0.6f * inst_vy + 0.4f * touchpad_velocity_y_;
        }
      }
      last_touchpad_scroll_time_ = event_time;
      ui::OhosEventSource::PostEvent(
          std::make_unique<ui::ScrollEvent>(
              ui::EventType::kScroll, location, root_location, event_time,
              scroll_flags, scroll_dx, scroll_dy, scroll_dx, scroll_dy,
              /*finger_count=*/2, ui::EventMomentumPhase::NONE, scroll_phase),
          target_widget);
      return;
    }

    if (!delta_x || !delta_y || (*delta_x == 0 && *delta_y == 0)) {
      return;
    }
    // HarmonyOS native mouse wheel axis values are reported in degrees (15 deg
    // per standard detent, pre-multiplied by system scroll step), whereas
    // Chromium's MouseWheelEvent uses kWheelDelta (120) per detent.
    const double wheel_scale =
        dispatch_source == "native"
            ? (static_cast<double>(ui::MouseWheelEvent::kWheelDelta) / 15.0)
            : 1.0;
    const int offset_x = ToWheelOffset(*delta_x * wheel_scale);
    const int offset_y = ToWheelOffset(*delta_y * wheel_scale);
    last_wheel_offset_y_ = offset_y;
    ui::UpdateOhosCursorScreenPoint(gfx::ToRoundedPoint(root_location));
    ui::OhosEventSource::PostEvent(
        std::make_unique<ui::MouseWheelEvent>(
            gfx::Vector2d(offset_x, offset_y), location, root_location,
            event_time, event_flags_ | mouse_button_flags_, 0),
        target_widget);
    return;
  }

  if (*pointer_type == "hover_enter" || *pointer_type == "hover_exit") {
    const ui::EventType hover_type = *pointer_type == "hover_enter"
                                         ? ui::EventType::kMouseEntered
                                         : ui::EventType::kMouseExited;
    if (*pointer_type == "hover_enter") {
      ui::SetOhosMousePointerActive(true);
    }
    last_dispatched_event_type_ = static_cast<int>(hover_type);
    ui::OhosEventSource::PostEvent(
        std::make_unique<ui::MouseEvent>(
            hover_type, location, root_location,
            NormalizeOhosTimestamp(raw_timestamp_ns),
            event_flags_ | mouse_button_flags_, 0),
        target_widget);
    return;
  }

  if (*pointer_type != "mouse") {
    return;
  }

  ui::SetOhosMousePointerActive(true);
  ui::UpdateOhosCursorScreenPoint(gfx::ToRoundedPoint(root_location));

  const int button_flag = ToMouseButtonFlag(button);
  ui::EventType event_type = ui::EventType::kMouseMoved;
  int changed_button_flags = 0;
  switch (*action) {
    case 0:
      if (button_flag && (mouse_button_flags_ & button_flag)) {
        WVLOG_W("Aura input router recovered a stale pressed mouse button");
        mouse_button_flags_ &= ~button_flag;
        ui::OhosEventSource::ResetPointerCaptures(
            target_widget != gfx::kNullAcceleratedWidget ? target_widget
                                                         : GetBoundWidget());
      }
      mouse_button_flags_ |= button_flag;
      changed_button_flags = button_flag;
      event_type = ui::EventType::kMousePressed;
      break;
    case 1:
      // HarmonyOS can report NONE_BUTTON on release. Preserve the button
      // transition from the current pressed state so Views receives a real
      // left-button release and menu commands can activate.
      changed_button_flags = button_flag ? button_flag : mouse_button_flags_;
      mouse_button_flags_ &= ~changed_button_flags;
      event_type = ui::EventType::kMouseReleased;
      break;
    case 2:
    case 3:
      event_type = mouse_button_flags_ ? ui::EventType::kMouseDragged
                                       : ui::EventType::kMouseMoved;
      break;
    case 13: {
      // Notify Aura/Views that capture was cancelled before clearing local
      // pointer state so active scrollbar/text drags unwind cleanly instead of
      // staying latched until the next click.
      const int cancel_flags = event_flags_ | mouse_button_flags_;
      ui::OhosEventSource::PostEvent(
          std::make_unique<ui::MouseEvent>(
              ui::EventType::kMouseCaptureChanged, location, root_location,
              NormalizeOhosTimestamp(raw_timestamp_ns), cancel_flags, 0),
          target_widget);
      ResetPointerState();
      last_dispatched_event_type_ =
          static_cast<int>(ui::EventType::kMouseCaptureChanged);
      return;
    }
    default:
      return;
  }

  // Chromium's native event factories retain the changed button in `flags`
  // for both press and release. MenuDelegate::IsTriggerableEvent() relies on
  // that invariant when deciding whether a mouse release executes a command.
  const int mouse_event_flags =
      event_flags_ | mouse_button_flags_ | changed_button_flags;
  last_mouse_event_flags_ = mouse_event_flags;
  last_mouse_changed_button_flags_ = changed_button_flags;
  last_dispatched_event_type_ = static_cast<int>(event_type);
  if (!ui::OhosEventSource::PostEvent(
          std::make_unique<ui::MouseEvent>(
              event_type, location, root_location,
              NormalizeOhosTimestamp(raw_timestamp_ns), mouse_event_flags,
              changed_button_flags),
          target_widget)) {
    WVLOG_W("Aura input router could not post mouse event action=%{public}d",
            *action);
  }
}

bool OhosAuraInputRouter::DispatchKeyEvent(const std::string& event_json) {
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(event_json, base::JSON_PARSE_RFC);
  if (!event) {
    WVLOG_W("Aura input router rejected malformed key JSON");
    return false;
  }
  std::optional<int> action = event->FindInt("action");
  std::optional<int> raw_key_code = event->FindInt("keyCode");
  if (!action || !raw_key_code) {
    WVLOG_W("Aura input router rejected incomplete key event");
    return false;
  }
  if (*action != ARKUI_KEY_EVENT_DOWN && *action != ARKUI_KEY_EVENT_UP) {
    return false;
  }
  if (IsSystemHardwareKey(*raw_key_code)) {
    return false;
  }
  const std::string* key_text = event->FindString("keyText");
  const std::u16string text =
      key_text ? base::UTF8ToUTF16(*key_text) : std::u16string();
  const ui::KeyboardCode key_code = ToKeyboardCode(*raw_key_code);
  const ui::DomCode dom_code = ToDomCode(*raw_key_code);
  const bool has_composed_text = key_code == ui::VKEY_UNKNOWN && key_text &&
                                 !key_text->empty() &&
                                 key_text->rfind("KEYCODE_", 0) != 0;
  const std::string* dispatch_source_value =
      event->FindString("dispatchSource");
  const std::string dispatch_source =
      dispatch_source_value ? *dispatch_source_value : "unknown";
  bool recovered_text = false;
  const bool is_dup =
      IsDuplicateKeyEvent(dispatch_source, *action, *raw_key_code,
                          has_composed_text, &recovered_text);
  const bool pressed = *action == ARKUI_KEY_EVENT_DOWN;
  if (is_dup) {
    if (recovered_text && pressed && !text.empty() &&
        !(event_flags_ &
          (ui::EF_CONTROL_DOWN | ui::EF_ALT_DOWN | ui::EF_COMMAND_DOWN))) {
      const gfx::AcceleratedWidget target = GetBoundWidget();
      for (char16_t character : text) {
        ui::OhosEventSource::PostEvent(
            std::make_unique<ui::KeyEvent>(ui::KeyEvent::FromCharacter(
                character, key_code, dom_code, event_flags_)),
            target);
      }
    }
    return true;
  }
  if (!focused_) {
    WVLOG_I("Aura input router regained focus from key event");
    focused_ = true;
  }

  bool is_repeat = false;
  if (pressed) {
    is_repeat = !pressed_raw_key_codes_.insert(*raw_key_code).second;
  } else {
    pressed_raw_key_codes_.erase(*raw_key_code);
  }

  std::optional<double> mod_states = FindNumber(*event, "modifierStates");
  std::optional<bool> caps_lock = event->FindBool("capsLock");
  const int modifier_flag = ModifierFlagForKey(key_code);
  if (mod_states) {
    event_flags_ =
        ApplyOsModifierMask(event_flags_, static_cast<uint64_t>(*mod_states));
    if (pressed) {
      event_flags_ |= modifier_flag;
    } else if (modifier_flag == ui::EF_COMMAND_DOWN) {
      // ArkUI_ModifierKeyName only reports Ctrl/Shift/Alt; clear Meta on
      // release so EF_COMMAND_DOWN does not remain latched until focus loss.
      event_flags_ &= ~ui::EF_COMMAND_DOWN;
    }
  } else {
    if (pressed) {
      event_flags_ |= modifier_flag;
    } else {
      event_flags_ &= ~modifier_flag;
    }
  }
  if (caps_lock) {
    if (*caps_lock) {
      event_flags_ |= ui::EF_CAPS_LOCK_ON;
    } else {
      event_flags_ &= ~ui::EF_CAPS_LOCK_ON;
    }
  } else if (pressed && key_code == ui::VKEY_CAPITAL) {
    event_flags_ ^= ui::EF_CAPS_LOCK_ON;
  }

  const int key_event_flags =
      event_flags_ | (is_repeat ? ui::EF_IS_REPEAT : 0);
  last_key_dom_code_ = dom_code;
  last_key_event_flags_ = key_event_flags;

  const ui::EventType event_type =
      pressed ? ui::EventType::kKeyPressed : ui::EventType::kKeyReleased;
  // To this component's window: see OhosEventSource::ResolveDispatchTarget.
  const gfx::AcceleratedWidget target = GetBoundWidget();
  const base::TimeTicks key_time =
      NormalizeOhosTimestamp(ExtractEventTimestampNs(*event).value_or(0));
  const bool has_direct_printable_text =
      pressed && key_code != ui::VKEY_UNKNOWN && text.size() == 1 &&
      key_text && key_text->rfind("KEYCODE_", 0) != 0 && text[0] >= 0x20 &&
      text[0] != 0x7f &&
      !(event_flags_ &
        (ui::EF_CONTROL_DOWN | ui::EF_ALT_DOWN | ui::EF_COMMAND_DOWN));
  std::unique_ptr<ui::KeyEvent> key_event =
      has_direct_printable_text
          ? std::make_unique<ui::KeyEvent>(
                event_type, key_code, dom_code, key_event_flags,
                ui::DomKey::FromCharacter(text[0]), key_time)
          : std::make_unique<ui::KeyEvent>(event_type, key_code, dom_code,
                                           key_event_flags, key_time);
  bool posted =
      ui::OhosEventSource::PostEvent(std::move(key_event), target);
  if (!posted) {
    WVLOG_W("Aura input router could not post key event code=%{public}d",
            *raw_key_code);
  }

  if (posted && pressed && has_composed_text && !text.empty() &&
      !(event_flags_ &
        (ui::EF_CONTROL_DOWN | ui::EF_ALT_DOWN | ui::EF_COMMAND_DOWN))) {
    for (char16_t character : text) {
      posted =
          ui::OhosEventSource::PostEvent(
              std::make_unique<ui::KeyEvent>(ui::KeyEvent::FromCharacter(
                  character, key_code, dom_code, key_event_flags)),
              target) &&
          posted;
    }
  }
  return posted;
}

}  // namespace ohos_nweb
