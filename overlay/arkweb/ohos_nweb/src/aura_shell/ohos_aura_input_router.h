// Copyright (c) 2026
// Licensed under the Apache License, Version 2.0.

#ifndef OHOS_NWEB_SRC_AURA_SHELL_OHOS_AURA_INPUT_ROUTER_H_
#define OHOS_NWEB_SRC_AURA_SHELL_OHOS_AURA_INPUT_ROUTER_H_

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_set>

#include "base/time/time.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/gfx/native_ui_types.h"

namespace ohos_nweb {

struct OhosNativeTouchEvent {
  int action = -1;
  int pointer_id = -1;
  float x = 0.0f;
  float y = 0.0f;
  float root_x = 0.0f;
  float root_y = 0.0f;
  bool root_window_relative = false;
  int tool_type = 0;
  float force = 0.0f;
  float tilt_x = 0.0f;
  float tilt_y = 0.0f;
  int64_t timestamp_ns = 0;
  bool is_historical = false;
  gfx::AcceleratedWidget target_widget = gfx::kNullAcceleratedWidget;
};

class OhosAuraInputRouter {
 public:
  explicit OhosAuraInputRouter(std::string component_id = {});
  OhosAuraInputRouter(const OhosAuraInputRouter&) = delete;
  OhosAuraInputRouter& operator=(const OhosAuraInputRouter&) = delete;
  ~OhosAuraInputRouter();

  void SetFocused(bool focused);
  void SetHasNativeAxisCallback(bool enabled);
  void ResetPointerState();
  void DispatchNativeTouchEvent(const OhosNativeTouchEvent& event);
  void DispatchPointerEvent(const std::string& event_json);
  bool DispatchKeyEvent(const std::string& event_json);

  bool focused_for_testing() const { return focused_; }
  int event_flags_for_testing() const { return event_flags_; }
  int mouse_button_flags_for_testing() const { return mouse_button_flags_; }
  double last_pointer_x_for_testing() const { return last_pointer_x_; }
  double last_pointer_y_for_testing() const { return last_pointer_y_; }
  double last_pointer_root_x_for_testing() const {
    return last_pointer_root_x_;
  }
  double last_pointer_root_y_for_testing() const {
    return last_pointer_root_y_;
  }
  int suppressed_pointer_events_for_testing() const {
    return suppressed_pointer_events_;
  }
  int suppressed_key_events_for_testing() const {
    return suppressed_key_events_;
  }
  int last_mouse_event_flags_for_testing() const {
    return last_mouse_event_flags_;
  }
  int last_mouse_changed_button_flags_for_testing() const {
    return last_mouse_changed_button_flags_;
  }
  int last_dispatched_event_type_for_testing() const {
    return last_dispatched_event_type_;
  }
  base::TimeTicks last_touch_timestamp_for_testing() const {
    return last_touch_timestamp_;
  }
  base::TimeTicks last_event_timestamp_for_testing() const {
    return last_event_timestamp_;
  }
  float last_touch_radius_x_for_testing() const { return last_touch_radius_x_; }
  float last_touch_force_for_testing() const { return last_touch_force_; }
  int last_touch_pointer_type_for_testing() const {
    return last_touch_pointer_type_;
  }
  ui::DomCode last_key_dom_code_for_testing() const {
    return last_key_dom_code_;
  }
  int last_key_event_flags_for_testing() const { return last_key_event_flags_; }
  int last_wheel_offset_y_for_testing() const { return last_wheel_offset_y_; }
  bool touchpad_scroll_active_for_testing() const {
    return touchpad_scroll_active_;
  }
  bool pinch_active_for_testing() const { return pinch_active_; }

 private:
  struct PointerDispatchRecord {
    std::string pointer_type;
    std::string dispatch_source;
    int action = -1;
    int pointer_id = -1;
    int button = -1;
    double x = 0.0;
    double y = 0.0;
    base::TimeTicks time;
    bool matched = false;
  };

  struct KeyDispatchRecord {
    std::string dispatch_source;
    int action = -1;
    int key_code = -1;
    base::TimeTicks time;
    bool matched = false;
    bool had_text = false;
  };

  bool IsDuplicatePointerEvent(const std::string& pointer_type,
                               const std::string& dispatch_source,
                               int action,
                               int pointer_id,
                               int button,
                               double x,
                               double y);
  bool IsDuplicateKeyEvent(const std::string& dispatch_source,
                           int action,
                           int key_code,
                           bool has_text,
                           bool* recovered_text = nullptr);
  gfx::AcceleratedWidget GetBoundWidget() const;
  base::TimeTicks NormalizeOhosTimestamp(int64_t timestamp_ns,
                                         bool clamp_monotonic_touch = false);

  const std::string component_id_;
  bool focused_ = false;
  bool has_native_axis_callback_ = false;
  bool pinch_active_ = false;
  double last_pinch_scale_ = 1.0;
  bool touchpad_scroll_active_ = false;
  base::TimeTicks last_touchpad_scroll_time_;
  float touchpad_velocity_x_ = 0.0f;
  float touchpad_velocity_y_ = 0.0f;
  int event_flags_ = 0;
  int mouse_button_flags_ = 0;
  std::string last_pointer_type_;
  std::string last_pointer_dispatch_source_;
  int last_pointer_action_ = -1;
  int last_pointer_id_ = -1;
  int last_pointer_button_ = -1;
  double last_pointer_x_ = 0.0;
  double last_pointer_y_ = 0.0;
  double last_pointer_root_x_ = 0.0;
  double last_pointer_root_y_ = 0.0;
  base::TimeTicks last_pointer_time_;
  std::deque<PointerDispatchRecord> recent_pointer_events_;
  std::deque<KeyDispatchRecord> recent_key_events_;
  std::unordered_set<int> pressed_raw_key_codes_;
  int suppressed_pointer_events_ = 0;
  int suppressed_key_events_ = 0;
  int last_mouse_event_flags_ = 0;
  int last_mouse_changed_button_flags_ = 0;
  int last_dispatched_event_type_ = 0;
  ui::DomCode last_key_dom_code_ = ui::DomCode::NONE;
  int last_key_event_flags_ = 0;
  int last_wheel_offset_y_ = 0;
  base::TimeTicks last_touch_timestamp_;
  base::TimeTicks last_event_timestamp_;
  float last_touch_radius_x_ = 0.0f;
  float last_touch_force_ = 0.0f;
  int last_touch_pointer_type_ = 0;
  bool has_clock_offset_ = false;
  base::TimeDelta clock_offset_;
};

}  // namespace ohos_nweb

#endif  // OHOS_NWEB_SRC_AURA_SHELL_OHOS_AURA_INPUT_ROUTER_H_
