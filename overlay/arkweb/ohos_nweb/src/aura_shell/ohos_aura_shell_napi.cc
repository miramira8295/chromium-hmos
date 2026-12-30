// Copyright (c) 2026
// Licensed under the Apache License, Version 2.0.

#include "ohos_nweb/src/aura_shell/ohos_aura_shell_napi.h"

#include <dlfcn.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "ace/xcomponent/native_interface_xcomponent.h"
#include "arkui/native_node_napi.h"
#include "arkui/ui_input_event.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/single_thread_task_runner.h"
#include "base/values.h"
#include "chrome/browser/ui/ohos/aura_shell_runtime_bridge.h"
#include "components/ohos_accessibility/accessibility_provider_ohos.h"
#include "components/ohos_system_service/system_service_ohos.h"
#include "content/public/browser/browser_thread.h"
#include "device/bluetooth/ohos/bluetooth_bridge_ohos.h"
#include "hilog/log.h"
#include "ohos_nweb/src/aura_shell/ohos_aura_shell_host.h"
#include "ohos_nweb/src/aura_shell/ohos_chrome_main_runner.h"
#include "ohos_nweb/src/nweb_hilog.h"
#include "services/device/usb/ohos/usb_bridge_ohos.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"
#include "ui/ozone/platform/ohos/ohos_output_color_config.h"
#include "ui/ozone/platform/ohos/ohos_overlay_api.h"

namespace ohos_nweb {
namespace {

using HostPtr = std::shared_ptr<OhosAuraShellHost>;
using HostMap = std::map<std::string, HostPtr>;
struct WindowActionEntry {
  std::mutex mutex;
  napi_threadsafe_function function = nullptr;
};
using WindowActionFunctionMap =
    std::map<std::string, std::shared_ptr<WindowActionEntry>>;
using BrowserEventFunctionMap = std::map<std::string, napi_threadsafe_function>;
using AuxiliaryWindowEventFunctionMap =
    std::map<std::string, napi_threadsafe_function>;
using BluetoothFunctionMap = std::map<std::string, napi_threadsafe_function>;
using UsbFunctionMap = std::map<std::string, napi_threadsafe_function>;
using SystemServiceFunctionMap =
    std::map<std::string, napi_threadsafe_function>;

constexpr char kAuxiliarySurfacePrefix[] = "aura_aux_";
constexpr char kPwaSurfacePrefix[] = "aura_pwa_";
constexpr char kBrowserSurfacePrefix[] = "aura_win_";

std::mutex& HostsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

HostMap& Hosts() {
  static base::NoDestructor<HostMap> hosts;
  return *hosts;
}

std::mutex& WindowActionFunctionsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

WindowActionFunctionMap& WindowActionFunctions() {
  static base::NoDestructor<WindowActionFunctionMap> functions;
  return *functions;
}

std::mutex& BrowserEventFunctionsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

BrowserEventFunctionMap& BrowserEventFunctions() {
  static base::NoDestructor<BrowserEventFunctionMap> functions;
  return *functions;
}

std::mutex& AuxiliaryWindowEventFunctionsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

AuxiliaryWindowEventFunctionMap& AuxiliaryWindowEventFunctions() {
  static base::NoDestructor<AuxiliaryWindowEventFunctionMap> functions;
  return *functions;
}

std::map<gfx::AcceleratedWidget, std::string>& AuxiliaryWindowTargets() {
  static base::NoDestructor<std::map<gfx::AcceleratedWidget, std::string>>
      targets;
  return *targets;
}

std::mutex& BluetoothFunctionsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

BluetoothFunctionMap& BluetoothFunctions() {
  static base::NoDestructor<BluetoothFunctionMap> functions;
  return *functions;
}

std::mutex& UsbFunctionsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

UsbFunctionMap& UsbFunctions() {
  static base::NoDestructor<UsbFunctionMap> functions;
  return *functions;
}

std::mutex& SystemServiceFunctionsMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

SystemServiceFunctionMap& SystemServiceFunctions() {
  static base::NoDestructor<SystemServiceFunctionMap> functions;
  return *functions;
}

bool IsAuxiliaryComponentId(const std::string& component_id) {
  return component_id.starts_with(kAuxiliarySurfacePrefix);
}

bool IsPwaComponentId(const std::string& component_id) {
  return component_id.starts_with(kPwaSurfacePrefix);
}

bool IsBrowserComponentId(const std::string& component_id) {
  return component_id.starts_with(kBrowserSurfacePrefix);
}

// A surface the shell hosts for a window of its own -- a popup, a PWA or a
// second browser window -- rather than the main one.
bool IsSecondaryComponentId(const std::string& component_id) {
  return IsAuxiliaryComponentId(component_id) ||
         IsPwaComponentId(component_id) ||
         IsBrowserComponentId(component_id);
}

void AddComponentEventTarget(const std::string& component_id,
                             base::DictValue* event) {
  if (!event) {
    return;
  }
  const gfx::AcceleratedWidget widget =
      ui::GetOhosAcceleratedWidgetForNativeSurface(component_id);
  if (widget != gfx::kNullAcceleratedWidget &&
      widget <= static_cast<gfx::AcceleratedWidget>(
                    std::numeric_limits<int>::max())) {
    event->Set("targetWidget", static_cast<int>(widget));
  }
}

// The window a component's input belongs to -- the main one's too. The main
// component used to send none, leaving its presses to be placed by screen
// point alone; with a second browser window filling the screen in a system
// window of its own, that window was "on top" and took every press made in
// the first. Popups drawn over a window still take presses over them: see
// OhosEventSource::ResolveDispatchTarget.
gfx::AcceleratedWidget GetComponentEventTarget(
    const std::string& component_id) {
  return ui::GetOhosAcceleratedWidgetForNativeSurface(component_id);
}

const char* WindowActionName(ui::OhosWindowAction action) {
  switch (action) {
    case ui::OhosWindowAction::kClose:
      return "close";
    case ui::OhosWindowAction::kEnterFullscreen:
      return "enterFullscreen";
    case ui::OhosWindowAction::kExitFullscreen:
      return "exitFullscreen";
    case ui::OhosWindowAction::kMaximize:
      return "maximize";
    case ui::OhosWindowAction::kMinimize:
      return "minimize";
    case ui::OhosWindowAction::kRestore:
      return "restore";
    case ui::OhosWindowAction::kStartMoving:
      return "startMoving";
  }
}

void CallJsWindowAction(napi_env env,
                        napi_value callback,
                        void* context,
                        void* data) {
  (void)context;
  std::unique_ptr<std::string> action(static_cast<std::string*>(data));
  if (!env || !callback || !action) {
    return;
  }

  napi_value receiver = nullptr;
  napi_value argument = nullptr;
  napi_get_undefined(env, &receiver);
  napi_create_string_utf8(env, action->c_str(), action->size(), &argument);
  napi_call_function(env, receiver, callback, 1, &argument, nullptr);
}

void DispatchWindowAction(std::shared_ptr<WindowActionEntry> entry,
                          ui::OhosWindowAction action) {
  std::lock_guard<std::mutex> lock(entry->mutex);
  if (!entry->function) {
    return;
  }
  auto action_name = std::make_unique<std::string>(WindowActionName(action));
  if (napi_call_threadsafe_function(entry->function, action_name.get(),
                                    napi_tsfn_nonblocking) == napi_ok) {
    action_name.release();
  }
}

void RegisterWindowActionFunction(napi_env env,
                                  const std::string& component_id,
                                  napi_value callback) {
  napi_valuetype callback_type = napi_undefined;
  if (napi_typeof(env, callback, &callback_type) != napi_ok ||
      callback_type != napi_function) {
    WVLOG_E("AuraShell window action handler is not a function");
    return;
  }

  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumAuraWindowAction", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function function = nullptr;
  if (napi_create_threadsafe_function(
          env, callback, nullptr, resource_name, 0, 1, nullptr, nullptr,
          nullptr, CallJsWindowAction, &function) != napi_ok) {
    WVLOG_E("AuraShell failed to create window action bridge");
    return;
  }

  napi_unref_threadsafe_function(env, function);
  std::shared_ptr<WindowActionEntry> entry;
  napi_threadsafe_function previous = nullptr;
  {
    std::lock_guard<std::mutex> lock(WindowActionFunctionsMutex());
    auto it = WindowActionFunctions().find(component_id);
    if (it != WindowActionFunctions().end()) {
      entry = it->second;
      std::lock_guard<std::mutex> entry_lock(entry->mutex);
      previous = entry->function;
      entry->function = function;
    } else {
      entry = std::make_shared<WindowActionEntry>();
      entry->function = function;
      WindowActionFunctions()[component_id] = entry;
    }
  }
  if (previous) {
    napi_release_threadsafe_function(previous, napi_tsfn_abort);
  } else {
    ui::SetOhosWindowActionCallback(
        component_id,
        base::BindRepeating(&DispatchWindowAction, std::move(entry)));
  }
}

void ReleaseWindowActionFunction(const std::string& component_id) {
  ui::SetOhosWindowActionCallback(component_id, {});
  std::shared_ptr<WindowActionEntry> entry;
  {
    std::lock_guard<std::mutex> lock(WindowActionFunctionsMutex());
    auto it = WindowActionFunctions().find(component_id);
    if (it == WindowActionFunctions().end()) {
      return;
    }
    entry = std::move(it->second);
    WindowActionFunctions().erase(it);
  }
  napi_threadsafe_function fn = nullptr;
  {
    std::lock_guard<std::mutex> entry_lock(entry->mutex);
    fn = entry->function;
    entry->function = nullptr;
  }
  if (fn) {
    napi_release_threadsafe_function(fn, napi_tsfn_abort);
  }
}

void CallJsBrowserEvent(napi_env env,
                        napi_value callback,
                        void* context,
                        void* data) {
  (void)context;
  std::unique_ptr<std::string> state_json(static_cast<std::string*>(data));
  if (!env || !callback || !state_json) {
    return;
  }

  napi_value receiver = nullptr;
  napi_value argument = nullptr;
  napi_get_undefined(env, &receiver);
  napi_create_string_utf8(env, state_json->c_str(), state_json->size(),
                          &argument);
  napi_call_function(env, receiver, callback, 1, &argument, nullptr);
}

bool DispatchBrowserEvent(gfx::AcceleratedWidget widget,
                          const std::string& state_json) {
  std::lock_guard<std::mutex> lock(BrowserEventFunctionsMutex());
  napi_threadsafe_function function = nullptr;
  std::string target_component;
  if (widget != gfx::kNullAcceleratedWidget) {
    const std::optional<std::string> component_id =
        ui::GetOhosNativeSurfaceComponentIdForWidget(widget);
    if (component_id) {
      auto target = BrowserEventFunctions().find(*component_id);
      if (target != BrowserEventFunctions().end()) {
        target_component = target->first;
        function = target->second;
      }
    }
  } else {
    auto main = BrowserEventFunctions().find("aura_shell");
    if (main != BrowserEventFunctions().end()) {
      target_component = main->first;
      function = main->second;
    } else {
      for (const auto& [component_id, candidate] : BrowserEventFunctions()) {
        if (!IsSecondaryComponentId(component_id)) {
          target_component = component_id;
          function = candidate;
          break;
        }
      }
    }
  }
  if (!function) {
    return false;
  }
  auto state_copy = std::make_unique<std::string>(state_json);
  if (napi_call_threadsafe_function(function, state_copy.get(),
                                    napi_tsfn_nonblocking) == napi_ok) {
    state_copy.release();
    return true;
  } else {
    WVLOG_W("AuraShell dropped browser state for component=%{public}s",
            target_component.c_str());
    return false;
  }
}

void RegisterBrowserEventFunction(napi_env env,
                                  const std::string& component_id,
                                  napi_value callback) {
  napi_valuetype callback_type = napi_undefined;
  if (napi_typeof(env, callback, &callback_type) != napi_ok ||
      callback_type != napi_function) {
    WVLOG_E("AuraShell browser event handler is not a function");
    return;
  }

  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumAuraBrowserState", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function function = nullptr;
  if (napi_create_threadsafe_function(
          env, callback, nullptr, resource_name, 0, 1, nullptr, nullptr,
          nullptr, CallJsBrowserEvent, &function) != napi_ok) {
    WVLOG_E("AuraShell failed to create browser state bridge");
    return;
  }
  napi_unref_threadsafe_function(env, function);
  napi_threadsafe_function previous = nullptr;
  {
    std::lock_guard<std::mutex> lock(BrowserEventFunctionsMutex());
    auto [it, inserted] = BrowserEventFunctions().emplace(component_id, function);
    if (!inserted) {
      previous = it->second;
      it->second = function;
    }
  }
  if (previous) {
    napi_release_threadsafe_function(previous, napi_tsfn_abort);
  }
  GetOhosChromeMainRunner().SetBrowserStateCallback(
      base::BindRepeating(&DispatchBrowserEvent));
}

void ReleaseBrowserEventFunction(const std::string& component_id) {
  bool callbacks_remain = false;
  napi_threadsafe_function released = nullptr;
  {
    std::lock_guard<std::mutex> lock(BrowserEventFunctionsMutex());
    auto it = BrowserEventFunctions().find(component_id);
    if (it != BrowserEventFunctions().end()) {
      released = it->second;
      BrowserEventFunctions().erase(it);
    }
    callbacks_remain = !BrowserEventFunctions().empty();
  }
  if (released) {
    napi_release_threadsafe_function(released, napi_tsfn_abort);
  }
  if (!callbacks_remain) {
    GetOhosChromeMainRunner().SetBrowserStateCallback({});
  }
}

bool DispatchBluetoothCommand(const std::string& command_json) {
  std::lock_guard<std::mutex> lock(BluetoothFunctionsMutex());
  napi_threadsafe_function function = nullptr;
  auto main = BluetoothFunctions().find("aura_shell");
  if (main != BluetoothFunctions().end()) {
    function = main->second;
  } else if (!BluetoothFunctions().empty()) {
    function = BluetoothFunctions().begin()->second;
  }
  if (!function) {
    return false;
  }
  auto command_copy = std::make_unique<std::string>(command_json);
  if (napi_call_threadsafe_function(function, command_copy.get(),
                                    napi_tsfn_nonblocking) == napi_ok) {
    command_copy.release();
    return true;
  }
  WVLOG_W("AuraShell dropped a Bluetooth command");
  return false;
}

void RegisterBluetoothFunction(napi_env env,
                               const std::string& component_id,
                               napi_value callback) {
  napi_valuetype callback_type = napi_undefined;
  if (napi_typeof(env, callback, &callback_type) != napi_ok ||
      callback_type != napi_function) {
    WVLOG_E("AuraShell Bluetooth handler is not a function");
    return;
  }

  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumAuraBluetooth", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function function = nullptr;
  if (napi_create_threadsafe_function(
          env, callback, nullptr, resource_name, 0, 1, nullptr, nullptr,
          nullptr, CallJsBrowserEvent, &function) != napi_ok) {
    WVLOG_E("AuraShell failed to create Bluetooth bridge");
    return;
  }
  napi_unref_threadsafe_function(env, function);
  napi_threadsafe_function previous = nullptr;
  {
    std::lock_guard<std::mutex> lock(BluetoothFunctionsMutex());
    auto it = BluetoothFunctions().find(component_id);
    if (it != BluetoothFunctions().end()) {
      previous = it->second;
      it->second = function;
    } else {
      BluetoothFunctions().emplace(component_id, function);
    }
  }
  if (previous) {
    napi_release_threadsafe_function(previous, napi_tsfn_abort);
  }
  device::SetBluetoothCommandCallbackOhos(
      base::BindRepeating(&DispatchBluetoothCommand));
}

void ReleaseBluetoothFunction(const std::string& component_id) {
  bool callbacks_remain = false;
  napi_threadsafe_function released = nullptr;
  {
    std::lock_guard<std::mutex> lock(BluetoothFunctionsMutex());
    auto it = BluetoothFunctions().find(component_id);
    if (it != BluetoothFunctions().end()) {
      released = it->second;
      BluetoothFunctions().erase(it);
    }
    callbacks_remain = !BluetoothFunctions().empty();
  }
  if (released) {
    napi_release_threadsafe_function(released, napi_tsfn_abort);
  }
  if (!callbacks_remain) {
    device::SetBluetoothCommandCallbackOhos(
        device::BluetoothCommandCallbackOhos());
    device::FailAllPendingBluetoothRequestsOhos(
        "HarmonyOS Bluetooth bridge disconnected");
  }
}

bool DispatchUsbCommand(const std::string& command_json) {
  std::lock_guard<std::mutex> lock(UsbFunctionsMutex());
  napi_threadsafe_function function = nullptr;
  auto main = UsbFunctions().find("aura_shell");
  if (main != UsbFunctions().end()) {
    function = main->second;
  } else if (!UsbFunctions().empty()) {
    function = UsbFunctions().begin()->second;
  }
  if (!function) {
    return false;
  }
  auto command_copy = std::make_unique<std::string>(command_json);
  if (napi_call_threadsafe_function(function, command_copy.get(),
                                    napi_tsfn_nonblocking) == napi_ok) {
    command_copy.release();
    return true;
  }
  WVLOG_W("AuraShell dropped a USB command");
  return false;
}

void RegisterUsbFunction(napi_env env,
                         const std::string& component_id,
                         napi_value callback) {
  napi_valuetype callback_type = napi_undefined;
  if (napi_typeof(env, callback, &callback_type) != napi_ok ||
      callback_type != napi_function) {
    WVLOG_E("AuraShell USB handler is not a function");
    return;
  }

  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumAuraUsb", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function function = nullptr;
  if (napi_create_threadsafe_function(
          env, callback, nullptr, resource_name, 0, 1, nullptr, nullptr,
          nullptr, CallJsBrowserEvent, &function) != napi_ok) {
    WVLOG_E("AuraShell failed to create USB bridge");
    return;
  }
  napi_unref_threadsafe_function(env, function);
  napi_threadsafe_function previous = nullptr;
  {
    std::lock_guard<std::mutex> lock(UsbFunctionsMutex());
    auto [it, inserted] = UsbFunctions().emplace(component_id, function);
    if (!inserted) {
      previous = it->second;
      it->second = function;
    }
  }
  if (previous) {
    napi_release_threadsafe_function(previous, napi_tsfn_abort);
  }
  device::SetUsbCommandCallbackOhos(base::BindRepeating(&DispatchUsbCommand));
}

void ReleaseUsbFunction(const std::string& component_id) {
  bool callbacks_remain = false;
  napi_threadsafe_function released = nullptr;
  {
    std::lock_guard<std::mutex> lock(UsbFunctionsMutex());
    auto it = UsbFunctions().find(component_id);
    if (it != UsbFunctions().end()) {
      released = it->second;
      UsbFunctions().erase(it);
    }
    callbacks_remain = !UsbFunctions().empty();
  }
  if (released) {
    napi_release_threadsafe_function(released, napi_tsfn_abort);
  }
  if (!callbacks_remain) {
    device::SetUsbCommandCallbackOhos(device::UsbCommandCallbackOhos());
    device::FailAllPendingUsbRequestsOhos("HarmonyOS USB bridge is unavailable");
  }
}

void DispatchAuxiliaryWindowEvent(const ui::OhosLogicalWindowState& state) {
  // Registering a listener on the ArkUI thread synchronously enumerates any
  // open windows. Resolve their Views metadata on Chromium UI. Re-check a
  // visible auxiliary widget there in case it has since closed or been hosted.
  if (!content::BrowserThread::CurrentlyOn(content::BrowserThread::UI) &&
      content::BrowserThread::IsThreadInitialized(content::BrowserThread::UI)) {
    auto runner = content::GetUIThreadTaskRunner({});
    if (state.visible && state.auxiliary && !state.destroyed) {
      runner->PostTask(FROM_HERE,
                       base::BindOnce(&ui::ReplayOhosAuxiliaryWindowState,
                                      state.widget));
    } else {
      runner->PostTask(FROM_HERE,
                       base::BindOnce(&DispatchAuxiliaryWindowEvent, state));
    }
    return;
  }
  base::DictValue event;
  event.Set("version", 1);
  event.Set("widget", static_cast<double>(state.widget));
  event.Set("componentId", std::string(kAuxiliarySurfacePrefix) +
                               base::NumberToString(state.widget));
  event.Set("x", state.bounds.x());
  event.Set("y", state.bounds.y());
  event.Set("width", state.bounds.width());
  event.Set("height", state.bounds.height());
  event.Set("visible", state.visible);
  event.Set("anchored", state.anchored);
  event.Set("destroyed", state.destroyed);
  event.Set("stackingOrder", static_cast<double>(state.stacking_order));
  if (std::optional<bool> modal =
          chrome::ohos::IsAuraShellWindowModal(state.widget)) {
    event.Set("modal", *modal);
  }
  event.Set("windowRole", "auxiliary");
  if (std::optional<bool> picture_in_picture =
          chrome::ohos::IsAuraShellPictureInPictureWindow(state.widget);
      picture_in_picture.value_or(false)) {
    event.Set("pictureInPicture", true);
  }
  std::string window_role = "auxiliary";
  bool is_devtools = false;
  const std::optional<chrome::ohos::AuraShellWindowMetadata> metadata =
      chrome::ohos::GetAuraShellWindowMetadata(state.widget);
  if (metadata) {
    event.Set("incognito", metadata->is_incognito);
    event.Set("browserPopup", metadata->is_web_popup);
  }
  if (metadata && metadata->is_devtools) {
    is_devtools = true;
    event.Set("devTools", true);
    event.Set("devToolsOwner", static_cast<double>(metadata->devtools_owner));
    event.Set("title", metadata->title);
    event.Set("url", metadata->url);
  } else if (metadata && metadata->is_pwa) {
    window_role = "pwa";
    event.Set("windowRole", window_role);
    event.Set("pwaAppId", metadata->app_id);
    event.Set("title", metadata->title);
    event.Set("url", metadata->url);
    event.Set("pwaStartUrl", metadata->start_url);
  } else if (metadata && metadata->is_browser) {
    // A browser window of its own, including desktop window.open() popups.
    // Keep its system-window surface and input routing out of the auxiliary
    // layout, which clamps notification bars to a fraction of the screen.
    window_role = "browser";
    event.Set("windowRole", window_role);
    event.Set("componentId", std::string(kBrowserSurfacePrefix) +
                                 base::NumberToString(state.widget));
    event.Set("title", metadata->title);
    event.Set("url", metadata->url);
  }

  gfx::AcceleratedWidget owner_widget = state.owner_widget;
  if (is_devtools && metadata->devtools_owner != gfx::kNullAcceleratedWidget) {
    owner_widget = metadata->devtools_owner;
  } else if (window_role == "auxiliary" &&
             owner_widget == gfx::kNullAcceleratedWidget && !state.destroyed) {
    owner_widget = chrome::ohos::GetAuraShellWindowOwnerWidget(state.widget);
  }
  if (owner_widget != gfx::kNullAcceleratedWidget) {
    event.Set("ownerWidget", static_cast<double>(owner_widget));
  }

  std::string state_json;
  if (!base::JSONWriter::Write(event, &state_json)) {
    return;
  }

  std::string owner_component;
  if (window_role == "auxiliary" && !is_devtools &&
      owner_widget != gfx::kNullAcceleratedWidget) {
    owner_component = ui::GetOhosComponentIdForWidget(owner_widget);
  }

  std::lock_guard<std::mutex> lock(AuxiliaryWindowEventFunctionsMutex());
  const auto& functions = AuxiliaryWindowEventFunctions();
  if (functions.empty()) {
    return;
  }

  std::vector<std::string> targets;
  if (state.destroyed) {
    auto recorded = AuxiliaryWindowTargets().find(state.widget);
    if (recorded != AuxiliaryWindowTargets().end()) {
      if (functions.contains(recorded->second)) {
        targets.push_back(recorded->second);
      }
      AuxiliaryWindowTargets().erase(recorded);
    } else if (window_role == "browser" || window_role == "pwa" ||
               is_devtools) {
      if (functions.contains("aura_shell")) {
        targets.emplace_back("aura_shell");
      } else {
        targets.push_back(functions.begin()->first);
      }
    } else {
      for (const auto& [component_id, function] : functions) {
        (void)function;
        targets.push_back(component_id);
      }
    }
  } else {
    std::string chosen;
    if (window_role == "browser" || window_role == "pwa" || is_devtools) {
      chosen = functions.contains("aura_shell") ? "aura_shell"
                                                : functions.begin()->first;
    } else if (!owner_component.empty() && functions.contains(owner_component)) {
      chosen = owner_component;
    } else {
      chosen = functions.contains("aura_shell") ? "aura_shell"
                                                : functions.begin()->first;
    }
    AuxiliaryWindowTargets()[state.widget] = chosen;
    targets.push_back(std::move(chosen));
  }

  for (const std::string& target_component : targets) {
    auto fn_it = functions.find(target_component);
    if (fn_it == functions.end()) {
      continue;
    }
    auto state_copy = std::make_unique<std::string>(state_json);
    if (napi_call_threadsafe_function(fn_it->second, state_copy.get(),
                                      napi_tsfn_nonblocking) == napi_ok) {
      state_copy.release();
    } else {
      WVLOG_W(
          "AuraShell dropped auxiliary window state for component=%{public}s",
          target_component.c_str());
    }
  }
}

void RegisterAuxiliaryWindowEventFunction(napi_env env,
                                          const std::string& component_id,
                                          napi_value callback) {
  napi_valuetype callback_type = napi_undefined;
  if (napi_typeof(env, callback, &callback_type) != napi_ok ||
      callback_type != napi_function) {
    WVLOG_E("AuraShell auxiliary window handler is not a function");
    return;
  }

  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumAuraAuxiliaryWindow", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function function = nullptr;
  if (napi_create_threadsafe_function(
          env, callback, nullptr, resource_name, 0, 1, nullptr, nullptr,
          nullptr, CallJsBrowserEvent, &function) != napi_ok) {
    WVLOG_E("AuraShell failed to create auxiliary window bridge");
    return;
  }
  napi_unref_threadsafe_function(env, function);
  napi_threadsafe_function previous = nullptr;
  bool should_register_callback = false;
  {
    std::lock_guard<std::mutex> lock(AuxiliaryWindowEventFunctionsMutex());
    const bool was_empty = AuxiliaryWindowEventFunctions().empty();
    auto [it, inserted] =
        AuxiliaryWindowEventFunctions().emplace(component_id, function);
    if (!inserted) {
      previous = it->second;
      it->second = function;
    }
    should_register_callback = was_empty || component_id == "aura_shell";
  }
  if (previous) {
    napi_release_threadsafe_function(previous, napi_tsfn_abort);
  }
  if (should_register_callback) {
    ui::SetOhosLogicalWindowStateCallback(
        base::BindRepeating(&DispatchAuxiliaryWindowEvent));
  }
}

void ReleaseAuxiliaryWindowEventFunction(const std::string& component_id) {
  bool callbacks_remain = false;
  napi_threadsafe_function released = nullptr;
  {
    std::lock_guard<std::mutex> lock(AuxiliaryWindowEventFunctionsMutex());
    auto it = AuxiliaryWindowEventFunctions().find(component_id);
    if (it != AuxiliaryWindowEventFunctions().end()) {
      released = it->second;
      AuxiliaryWindowEventFunctions().erase(it);
    }
    callbacks_remain = !AuxiliaryWindowEventFunctions().empty();
    if (!callbacks_remain) {
      AuxiliaryWindowTargets().clear();
    }
  }
  if (released) {
    napi_release_threadsafe_function(released, napi_tsfn_abort);
  }
  if (!callbacks_remain) {
    ui::SetOhosLogicalWindowStateCallback({});
  }
}

HostPtr EnsureHost(const std::string& component_id);
HostPtr FindHost(const std::string& component_id);
HostPtr TakeHost(const std::string& component_id);

std::optional<std::string> ReadNativeComponentId(
    OH_NativeXComponent* component) {
  char id[OH_XCOMPONENT_ID_LEN_MAX + 1] = {};
  uint64_t size = sizeof(id);
  if (OH_NativeXComponent_GetXComponentId(component, id, &size) !=
      OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    return std::nullopt;
  }
  return std::string(id);
}

void ReadNativeSurfaceGeometry(OH_NativeXComponent* component,
                               void* window,
                               double* x,
                               double* y,
                               uint64_t* width,
                               uint64_t* height) {
  if (OH_NativeXComponent_GetXComponentOffset(component, window, x, y) !=
      OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    *x = 0.0;
    *y = 0.0;
  }
  if (OH_NativeXComponent_GetXComponentSize(component, window, width, height) !=
      OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    *width = 0;
    *height = 0;
  }
}

void NativeSurfaceCreated(OH_NativeXComponent* component, void* window) {
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id || !window) {
    return;
  }
  double x = 0.0;
  double y = 0.0;
  uint64_t width = 0;
  uint64_t height = 0;
  ReadNativeSurfaceGeometry(component, window, &x, &y, &width, &height);

  EnsureHost(*component_id)
      ->OnNativeSurfaceCreated(window, x, y, static_cast<double>(width),
                               static_cast<double>(height));
  ohos_accessibility::RegisterProvider(*component_id, component, window);
}

void NativeSurfaceChanged(OH_NativeXComponent* component, void* window) {
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id || !window) {
    return;
  }
  double x = 0.0;
  double y = 0.0;
  uint64_t width = 0;
  uint64_t height = 0;
  ReadNativeSurfaceGeometry(component, window, &x, &y, &width, &height);

  EnsureHost(*component_id)
      ->OnNativeSurfaceChanged(window, x, y, static_cast<double>(width),
                               static_cast<double>(height));
  ohos_accessibility::RegisterProvider(*component_id, component, window);
}

void NativeSurfaceDestroyed(OH_NativeXComponent* component, void* window) {
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id) {
    return;
  }
  ui::SetOhosVerifiedOverlayOutput(
      ui::GetOhosAcceleratedWidgetForNativeSurface(*component_id), false);
  if (const auto* api = ui::GetOhosOverlayApi()) {
    if (IsAuxiliaryComponentId(*component_id)) {
      api->detach(component_id->c_str());
    } else {
      api->disconnect(component_id->c_str());
    }
  }
  ohos_accessibility::UnregisterProvider(*component_id, window);
  if (IsAuxiliaryComponentId(*component_id)) {
    ReleaseBrowserEventFunction(*component_id);
  }
  HostPtr host = IsAuxiliaryComponentId(*component_id)
                     ? TakeHost(*component_id)
                     : FindHost(*component_id);
  if (host) {
    host->OnNativeSurfaceDestroyed(window);
  }
}

std::atomic<bool> g_has_native_axis_callback{false};

void NativeDispatchAxisEvent(OH_NativeXComponent* component,
                             ArkUI_UIInputEvent* axis_event,
                             ArkUI_UIInputEvent_Type type);

void NativeDispatchTouchEvent(OH_NativeXComponent* component, void* window) {
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id || !window) {
    return;
  }

  OH_NativeXComponent_TouchEvent touch_event = {};
  if (OH_NativeXComponent_GetTouchEvent(component, window, &touch_event) !=
      OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    return;
  }

  OH_NativeXComponent_EventSourceType source_type =
      OH_NATIVEXCOMPONENT_SOURCE_TYPE_UNKNOWN;
  OH_NativeXComponent_GetTouchEventSourceType(component, touch_event.id,
                                              &source_type);

  uint32_t point_index = 0;
  for (uint32_t index = 0; index < touch_event.numPoints &&
                           index < OH_NATIVE_XCOMPONENT_MAX_TOUCH_POINTS_NUMBER;
       ++index) {
    if (touch_event.touchPoints[index].id == touch_event.id) {
      point_index = index;
      break;
    }
  }
  OH_NativeXComponent_TouchPointToolType tool_type =
      OH_NATIVEXCOMPONENT_TOOL_TYPE_UNKNOWN;
  OH_NativeXComponent_GetTouchPointToolType(component, point_index, &tool_type);

  const bool is_mouse_like =
      source_type == OH_NATIVEXCOMPONENT_SOURCE_TYPE_MOUSE ||
      source_type == OH_NATIVEXCOMPONENT_SOURCE_TYPE_TOUCHPAD ||
      tool_type == OH_NATIVEXCOMPONENT_TOOL_TYPE_MOUSE;
  if (touch_event.type != OH_NATIVEXCOMPONENT_MOVE) {
    WVLOG_W(
        "AuraShell native touch action=%{public}d id=%{public}d "
        "source=%{public}d tool=%{public}d suppressed=%{public}d "
        "x=%{public}.1f y=%{public}.1f screenX=%{public}.1f "
        "screenY=%{public}.1f",
        static_cast<int>(touch_event.type), touch_event.id,
        static_cast<int>(source_type), static_cast<int>(tool_type),
        is_mouse_like, touch_event.x, touch_event.y, touch_event.screenX,
        touch_event.screenY);
  }
  if (is_mouse_like) {
    return;
  }

  HostPtr host = FindHost(*component_id);
  if (!host) {
    return;
  }
  if (touch_event.type == OH_NATIVEXCOMPONENT_DOWN &&
      !IsAuxiliaryComponentId(*component_id)) {
    host->OnFocusChanged(true);
  }

  const gfx::AcceleratedWidget target_widget =
      GetComponentEventTarget(*component_id);
  const auto dispatch_point = [&](uint32_t idx, int action, int32_t pointer_id,
                                  float x, float y, float force, int64_t ts) {
    float display_x = 0.0f;
    float display_y = 0.0f;
    const bool has_display =
        OH_NativeXComponent_GetTouchPointDisplayX(component, idx, &display_x) ==
            OH_NATIVEXCOMPONENT_RESULT_SUCCESS &&
        OH_NativeXComponent_GetTouchPointDisplayY(component, idx, &display_y) ==
            OH_NATIVEXCOMPONENT_RESULT_SUCCESS;
    OH_NativeXComponent_TouchPointToolType point_tool = tool_type;
    OH_NativeXComponent_GetTouchPointToolType(component, idx, &point_tool);
    float tilt_x = 0.0f;
    float tilt_y = 0.0f;
    OH_NativeXComponent_GetTouchPointTiltX(component, idx, &tilt_x);
    OH_NativeXComponent_GetTouchPointTiltY(component, idx, &tilt_y);
    host->DispatchNativeTouchEvent({
        .action = action,
        .pointer_id = pointer_id,
        .x = x,
        .y = y,
        // When display coordinates are unavailable, fall back to surface-local
        // x/y rather than window-relative pt.screenX/Y because surface->bounds
        // already includes the component's window offset (avoiding double
        // offset by the top bar height).
        .root_x = has_display ? display_x : x,
        .root_y = has_display ? display_y : y,
        .root_window_relative = !has_display,
        .tool_type = static_cast<int>(point_tool),
        .force = force,
        .tilt_x = tilt_x,
        .tilt_y = tilt_y,
        .timestamp_ns = ts,
        .target_widget = target_widget,
    });
  };

  const uint32_t point_count = std::min<uint32_t>(
      touch_event.numPoints, OH_NATIVE_XCOMPONENT_MAX_TOUCH_POINTS_NUMBER);
  if (touch_event.type == OH_NATIVEXCOMPONENT_MOVE && point_count > 0) {
    // Extract sub-frame 240Hz historical touch samples collected before this
    // frame's final MOVE so VelocityTracker and PointerEvent.getCoalescedEvents
    // receive smooth high-frequency motion samples.
    int32_t hist_size = 0;
    OH_NativeXComponent_HistoricalPoint* hist_points = nullptr;
    if (OH_NativeXComponent_GetHistoricalPoints(component, window, &hist_size,
                                                &hist_points) ==
            OH_NATIVEXCOMPONENT_RESULT_SUCCESS &&
        hist_size > 0 && hist_points) {
      struct ActiveMovePointInfo {
        int32_t id = -1;
        int64_t current_ts = 0;
        bool has_display = false;
        float display_offset_x = 0.0f;
        float display_offset_y = 0.0f;
        int tool_type = 0;
      };
      std::vector<ActiveMovePointInfo> active_points;
      active_points.reserve(point_count);
      for (uint32_t i = 0; i < point_count; ++i) {
        const OH_NativeXComponent_TouchPoint& pt = touch_event.touchPoints[i];
        if (pt.type != OH_NATIVEXCOMPONENT_MOVE) {
          continue;
        }
        float display_x = 0.0f;
        float display_y = 0.0f;
        const bool has_display =
            OH_NativeXComponent_GetTouchPointDisplayX(component, i,
                                                      &display_x) ==
                OH_NATIVEXCOMPONENT_RESULT_SUCCESS &&
            OH_NativeXComponent_GetTouchPointDisplayY(component, i,
                                                      &display_y) ==
                OH_NATIVEXCOMPONENT_RESULT_SUCCESS;
        OH_NativeXComponent_TouchPointToolType pt_tool = tool_type;
        OH_NativeXComponent_GetTouchPointToolType(component, i, &pt_tool);
        active_points.push_back({
            .id = pt.id,
            .current_ts = pt.timeStamp > 0 ? pt.timeStamp : touch_event.timeStamp,
            .has_display = has_display,
            .display_offset_x = has_display ? (display_x - pt.screenX) : 0.0f,
            .display_offset_y = has_display ? (display_y - pt.screenY) : 0.0f,
            .tool_type = static_cast<int>(pt_tool),
        });
      }

      if (!active_points.empty()) {
        struct HistoricalDispatchItem {
          OH_NativeXComponent_HistoricalPoint point;
          const ActiveMovePointInfo* active_info;
        };
        std::vector<HistoricalDispatchItem> kept;
        kept.reserve(std::min<int32_t>(hist_size, 32));
        for (int32_t h = 0; h < hist_size; ++h) {
          const OH_NativeXComponent_HistoricalPoint& hp = hist_points[h];
          if (hp.type != OH_NATIVEXCOMPONENT_MOVE || hp.timeStamp <= 0 ||
              hp.sourceTool == OH_NATIVEXCOMPONENT_SOURCETOOL_MOUSE ||
              hp.sourceTool == OH_NATIVEXCOMPONENT_SOURCETOOL_TOUCHPAD) {
            continue;
          }
          const ActiveMovePointInfo* matched = nullptr;
          for (const ActiveMovePointInfo& info : active_points) {
            if (info.id == hp.id &&
                (info.current_ts <= 0 || hp.timeStamp < info.current_ts)) {
              matched = &info;
              break;
            }
          }
          if (matched) {
            kept.push_back({hp, matched});
          }
        }
        if (!kept.empty()) {
          std::stable_sort(kept.begin(), kept.end(),
                           [](const HistoricalDispatchItem& a,
                              const HistoricalDispatchItem& b) {
                             return a.point.timeStamp < b.point.timeStamp;
                           });
          constexpr size_t kMaxHistoricalPerFrame = 16;
          const size_t start_idx =
              kept.size() > kMaxHistoricalPerFrame
                  ? kept.size() - kMaxHistoricalPerFrame
                  : 0;
          for (size_t idx = start_idx; idx < kept.size(); ++idx) {
            const OH_NativeXComponent_HistoricalPoint& hp = kept[idx].point;
            const ActiveMovePointInfo& info = *kept[idx].active_info;
            const int hp_tool =
                hp.sourceTool != OH_NATIVEXCOMPONENT_SOURCETOOL_UNKNOWN
                    ? static_cast<int>(hp.sourceTool)
                    : info.tool_type;
            host->DispatchNativeTouchEvent({
                .action = static_cast<int>(OH_NATIVEXCOMPONENT_MOVE),
                .pointer_id = hp.id,
                .x = hp.x,
                .y = hp.y,
                .root_x = info.has_display
                              ? (hp.screenX + info.display_offset_x)
                              : hp.x,
                .root_y = info.has_display
                              ? (hp.screenY + info.display_offset_y)
                              : hp.y,
                .root_window_relative = !info.has_display,
                .tool_type = hp_tool,
                .force = hp.force,
                .tilt_x = hp.titlX,
                .tilt_y = hp.titlY,
                .timestamp_ns = hp.timeStamp,
                .is_historical = true,
                .target_widget = target_widget,
            });
          }
        }
      }
    }
  }
  if ((touch_event.type == OH_NATIVEXCOMPONENT_MOVE ||
       touch_event.type == OH_NATIVEXCOMPONENT_CANCEL) &&
      point_count > 0) {
    bool dispatched_any = false;
    for (uint32_t i = 0; i < point_count; ++i) {
      const OH_NativeXComponent_TouchPoint& pt = touch_event.touchPoints[i];
      if (touch_event.type == OH_NATIVEXCOMPONENT_MOVE &&
          pt.type != OH_NATIVEXCOMPONENT_MOVE) {
        continue;
      }
      if (touch_event.type == OH_NATIVEXCOMPONENT_CANCEL &&
          pt.type != OH_NATIVEXCOMPONENT_CANCEL && !pt.isPressed) {
        continue;
      }
      dispatch_point(i, static_cast<int>(touch_event.type), pt.id, pt.x, pt.y,
                     pt.force, pt.timeStamp);
      dispatched_any = true;
    }
    if (dispatched_any) {
      return;
    }
  } else if ((touch_event.type == OH_NATIVEXCOMPONENT_DOWN ||
              touch_event.type == OH_NATIVEXCOMPONENT_UP) &&
             point_count > 1) {
    // Preserve concurrent movement of other active fingers carried in the same
    // frame as a secondary finger DOWN/UP so multi-touch pinches and drags do
    // not lose a sample.
    for (uint32_t i = 0; i < point_count; ++i) {
      const OH_NativeXComponent_TouchPoint& pt = touch_event.touchPoints[i];
      if (pt.id == touch_event.id || pt.type != OH_NATIVEXCOMPONENT_MOVE) {
        continue;
      }
      dispatch_point(i, static_cast<int>(OH_NATIVEXCOMPONENT_MOVE), pt.id, pt.x,
                     pt.y, pt.force, pt.timeStamp);
    }
  }

  dispatch_point(point_index, static_cast<int>(touch_event.type), touch_event.id,
                 touch_event.x, touch_event.y, touch_event.force,
                 touch_event.timeStamp);
}

int NormalizeNativeMouseAction(OH_NativeXComponent_MouseEventAction action) {
  switch (action) {
    case OH_NATIVEXCOMPONENT_MOUSE_PRESS:
      return 0;
    case OH_NATIVEXCOMPONENT_MOUSE_RELEASE:
      return 1;
    case OH_NATIVEXCOMPONENT_MOUSE_MOVE:
      return 2;
    case OH_NATIVEXCOMPONENT_MOUSE_CANCEL:
      return 13;
    case OH_NATIVEXCOMPONENT_MOUSE_NONE:
      return -1;
  }
  return -1;
}

int NormalizeNativeMouseButton(OH_NativeXComponent_MouseEventButton button) {
  switch (button) {
    case OH_NATIVEXCOMPONENT_LEFT_BUTTON:
      return 0;
    case OH_NATIVEXCOMPONENT_RIGHT_BUTTON:
      return 1;
    case OH_NATIVEXCOMPONENT_MIDDLE_BUTTON:
      return 2;
    case OH_NATIVEXCOMPONENT_BACK_BUTTON:
      return 3;
    case OH_NATIVEXCOMPONENT_FORWARD_BUTTON:
      return 4;
    case OH_NATIVEXCOMPONENT_NONE_BUTTON:
      return -1;
  }
  return -1;
}

void NativeDispatchMouseEvent(OH_NativeXComponent* component, void* window) {
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id || !window) {
    return;
  }

  OH_NativeXComponent_MouseEvent mouse_event = {};
  if (OH_NativeXComponent_GetMouseEvent(component, window, &mouse_event) !=
      OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    return;
  }
  const int action = NormalizeNativeMouseAction(mouse_event.action);
  if (action < 0) {
    return;
  }
  if (action == 0 || action == 1) {
    WVLOG_W(
        "AuraShell native mouse action=%{public}d button=%{public}d "
        "x=%{public}.1f y=%{public}.1f screenX=%{public}.1f "
        "screenY=%{public}.1f",
        action, NormalizeNativeMouseButton(mouse_event.button), mouse_event.x,
        mouse_event.y, mouse_event.screenX, mouse_event.screenY);
  }

  base::DictValue event;
  event.Set("action", action);
  event.Set("pointerType", "mouse");
  event.Set("dispatchSource", "native");
  event.Set("pointerId", 0);
  event.Set("button", NormalizeNativeMouseButton(mouse_event.button));
  event.Set("x", static_cast<double>(mouse_event.x));
  event.Set("y", static_cast<double>(mouse_event.y));
  event.Set("rootX", static_cast<double>(mouse_event.screenX));
  event.Set("rootY", static_cast<double>(mouse_event.screenY));
  // Unlike native touch events on HarmonyOS PC, native mouse screen
  // coordinates are already global-display coordinates. Adding the
  // application window origin again routes clicks outside every Aura widget.
  event.Set("rootWindowRelative", false);
  event.Set("physicalPixels", true);
  event.Set("timestamp", static_cast<double>(mouse_event.timestamp));
  using GetExtraMouseFn = int32_t (*)(OH_NativeXComponent*, void**);
  using GetMouseModFn = int32_t (*)(void*, uint64_t*);
  static const auto get_extra_mouse = reinterpret_cast<GetExtraMouseFn>(
      dlsym(RTLD_DEFAULT, "OH_NativeXComponent_GetExtraMouseEventInfo"));
  static const auto get_mouse_mods = reinterpret_cast<GetMouseModFn>(
      dlsym(RTLD_DEFAULT, "OH_NativeXComponent_GetMouseEventModifierKeyStates"));
  if (get_extra_mouse && get_mouse_mods) {
    void* extra_info = nullptr;
    uint64_t mod_states = 0;
    if (get_extra_mouse(component, &extra_info) ==
            OH_NATIVEXCOMPONENT_RESULT_SUCCESS &&
        extra_info &&
        get_mouse_mods(extra_info, &mod_states) ==
            OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
      event.Set("modifierStates", static_cast<double>(mod_states));
    }
  }
  AddComponentEventTarget(*component_id, &event);

  std::string event_json;
  if (!base::JSONWriter::Write(event, &event_json)) {
    return;
  }
  HostPtr host = FindHost(*component_id);
  if (!host) {
    return;
  }
  if (action == 0 && !IsAuxiliaryComponentId(*component_id)) {
    host->OnFocusChanged(true);
  }
  host->DispatchPointerEvent(event_json);
}

void NativeDispatchHoverEvent(OH_NativeXComponent* component, bool is_hover) {
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id) {
    return;
  }
  HostPtr host = FindHost(*component_id);
  if (!host) {
    return;
  }
  base::DictValue event;
  event.Set("action", is_hover ? 15 : 14);
  event.Set("pointerType", is_hover ? "hover_enter" : "hover_exit");
  event.Set("dispatchSource", "native");
  event.Set("pointerId", 0);
  event.Set("button", -1);
  event.Set("x", 0.0);
  event.Set("y", 0.0);
  event.Set("useLastPointer", true);
  event.Set("physicalPixels", true);
  AddComponentEventTarget(*component_id, &event);
  std::string event_json;
  if (base::JSONWriter::Write(event, &event_json)) {
    host->DispatchPointerEvent(event_json);
  }
}

void NativeDispatchAxisEvent(OH_NativeXComponent* component,
                             ArkUI_UIInputEvent* axis_event,
                             ArkUI_UIInputEvent_Type type) {
  if (type != ARKUI_UIINPUTEVENT_TYPE_AXIS || !axis_event) {
    return;
  }
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id) {
    return;
  }
  HostPtr host = FindHost(*component_id);
  if (!host) {
    return;
  }
  using GetAxisActionFn = int32_t (*)(const ArkUI_UIInputEvent*);
  using GetModKeysFn = int32_t (*)(const ArkUI_UIInputEvent*, uint64_t*);
  using GetCoordFn = float (*)(const ArkUI_UIInputEvent*);
  using HasAxisFn = int32_t (*)(const ArkUI_UIInputEvent*, int32_t);
  static const auto get_axis_action = reinterpret_cast<GetAxisActionFn>(
      dlsym(RTLD_DEFAULT, "OH_ArkUI_AxisEvent_GetAxisAction"));
  static const auto get_ui_mods = reinterpret_cast<GetModKeysFn>(
      dlsym(RTLD_DEFAULT, "OH_ArkUI_UIInputEvent_GetModifierKeyStates"));
  static const auto get_global_display_x = reinterpret_cast<GetCoordFn>(
      dlsym(RTLD_DEFAULT, "OH_ArkUI_PointerEvent_GetGlobalDisplayX"));
  static const auto get_global_display_y = reinterpret_cast<GetCoordFn>(
      dlsym(RTLD_DEFAULT, "OH_ArkUI_PointerEvent_GetGlobalDisplayY"));
  static const auto has_axis_fn = reinterpret_cast<HasAxisFn>(
      dlsym(RTLD_DEFAULT, "OH_ArkUI_AxisEvent_HasAxis"));

  const int32_t axis_action = get_axis_action ? get_axis_action(axis_event) : 2;
  const int32_t source_type = OH_ArkUI_UIInputEvent_GetSourceType(axis_event);
  const int32_t tool_type = OH_ArkUI_UIInputEvent_GetToolType(axis_event);
  // OH_ArkUI_PointerEvent_Get* APIs return logical pixels (vp), not physical
  // pixels. Leave physicalPixels=false so OhosAuraInputRouter scales them by
  // surface density into physical pixels once before Aura divides by DPR.
  const float x = OH_ArkUI_PointerEvent_GetX(axis_event);
  const float y = OH_ArkUI_PointerEvent_GetY(axis_event);
  const float display_x = get_global_display_x
                              ? get_global_display_x(axis_event)
                              : OH_ArkUI_PointerEvent_GetDisplayX(axis_event);
  const float display_y = get_global_display_y
                              ? get_global_display_y(axis_event)
                              : OH_ArkUI_PointerEvent_GetDisplayY(axis_event);
  const double vert = OH_ArkUI_AxisEvent_GetVerticalAxisValue(axis_event);
  const double horiz = OH_ArkUI_AxisEvent_GetHorizontalAxisValue(axis_event);
  const double pinch = OH_ArkUI_AxisEvent_GetPinchAxisScaleValue(axis_event);
  const int64_t timestamp = OH_ArkUI_UIInputEvent_GetEventTime(axis_event);

  base::DictValue event;
  event.Set("action", axis_action);
  event.Set("axisAction", axis_action);
  event.Set("pointerType", "wheel");
  event.Set("dispatchSource", "native");
  event.Set("sourceType", source_type);
  event.Set("toolType", tool_type);
  event.Set("pointerId", 0);
  event.Set("button", 0);
  event.Set("x", static_cast<double>(x));
  event.Set("y", static_cast<double>(y));
  event.Set("rootX", static_cast<double>(display_x));
  event.Set("rootY", static_cast<double>(display_y));
  event.Set("rootWindowRelative", false);
  event.Set("physicalPixels", false);
  event.Set("deltaX", -horiz);
  event.Set("deltaY", -vert);
  event.Set("pinchScale", pinch);
  if (has_axis_fn) {
    // UI_AXIS_TYPE_PINCH_AXIS == 2 (OHOS API 22+).
    event.Set("hasPinchAxis", has_axis_fn(axis_event, 2) != 0);
  }
  event.Set("timestamp", static_cast<double>(timestamp));
  if (get_ui_mods) {
    uint64_t mod_states = 0;
    if (get_ui_mods(axis_event, &mod_states) == 0) {
      event.Set("modifierStates", static_cast<double>(mod_states));
    }
  }
  AddComponentEventTarget(*component_id, &event);
  std::string event_json;
  if (base::JSONWriter::Write(event, &event_json)) {
    host->DispatchPointerEvent(event_json);
  }
}

void NativeFocusEvent(OH_NativeXComponent* component, void* window) {
  (void)window;
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id) {
    return;
  }
  if (!IsAuxiliaryComponentId(*component_id)) {
    if (HostPtr host = FindHost(*component_id)) {
      host->OnFocusChanged(true);
    }
  }
}

void NativeBlurEvent(OH_NativeXComponent* component, void* window) {
  (void)window;
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id) {
    return;
  }
  if (!IsAuxiliaryComponentId(*component_id)) {
    if (HostPtr host = FindHost(*component_id)) {
      host->OnFocusChanged(false);
    }
  }
}

bool NativeDispatchKeyEvent(OH_NativeXComponent* component, void* window) {
  (void)window;
  std::optional<std::string> component_id = ReadNativeComponentId(component);
  if (!component_id) {
    return false;
  }

  OH_NativeXComponent_KeyEvent* key_event = nullptr;
  if (OH_NativeXComponent_GetKeyEvent(component, &key_event) !=
          OH_NATIVEXCOMPONENT_RESULT_SUCCESS ||
      !key_event) {
    return false;
  }

  OH_NativeXComponent_KeyAction action = OH_NATIVEXCOMPONENT_KEY_ACTION_UNKNOWN;
  OH_NativeXComponent_KeyCode key_code = KEY_UNKNOWN;
  OH_NativeXComponent_EventSourceType source_type =
      OH_NATIVEXCOMPONENT_SOURCE_TYPE_UNKNOWN;
  int64_t timestamp = 0;
  if (OH_NativeXComponent_GetKeyEventAction(key_event, &action) !=
          OH_NATIVEXCOMPONENT_RESULT_SUCCESS ||
      OH_NativeXComponent_GetKeyEventCode(key_event, &key_code) !=
          OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    return false;
  }
  OH_NativeXComponent_GetKeyEventSourceType(key_event, &source_type);
  OH_NativeXComponent_GetKeyEventTimestamp(key_event, &timestamp);

  using GetKeyModFn = int32_t (*)(OH_NativeXComponent_KeyEvent*, uint64_t*);
  using GetKeyCapsFn = int32_t (*)(OH_NativeXComponent_KeyEvent*, bool*);
  static const auto get_key_mods = reinterpret_cast<GetKeyModFn>(
      dlsym(RTLD_DEFAULT, "OH_NativeXComponent_GetKeyEventModifierKeyStates"));
  static const auto get_key_caps = reinterpret_cast<GetKeyCapsFn>(
      dlsym(RTLD_DEFAULT, "OH_NativeXComponent_GetKeyEventCapsLockState"));

  base::DictValue event;
  event.Set("action", static_cast<int>(action));
  event.Set("keyCode", static_cast<int>(key_code));
  event.Set("keyText", "");
  event.Set("dispatchSource", "native");
  event.Set("sourceTool", static_cast<int>(source_type));
  event.Set("timestamp", static_cast<double>(timestamp));
  if (get_key_mods) {
    uint64_t mod_states = 0;
    if (get_key_mods(key_event, &mod_states) ==
        OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
      event.Set("modifierStates", static_cast<double>(mod_states));
    }
  }
  if (get_key_caps) {
    bool caps_lock = false;
    if (get_key_caps(key_event, &caps_lock) ==
        OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
      event.Set("capsLock", caps_lock);
    }
  }

  std::string event_json;
  if (!base::JSONWriter::Write(event, &event_json)) {
    return false;
  }

  HostPtr host = FindHost(*component_id);
  return host && host->DispatchKeyEvent(event_json);
}

OH_NativeXComponent_Callback g_native_xcomponent_callbacks = {
    .OnSurfaceCreated = NativeSurfaceCreated,
    .OnSurfaceChanged = NativeSurfaceChanged,
    .OnSurfaceDestroyed = NativeSurfaceDestroyed,
    .DispatchTouchEvent = NativeDispatchTouchEvent,
};

OH_NativeXComponent_MouseEvent_Callback g_native_mouse_callbacks = {
    .DispatchMouseEvent = NativeDispatchMouseEvent,
    .DispatchHoverEvent = NativeDispatchHoverEvent,
};

void RegisterNativeXComponentCallbacks(napi_env env, napi_value exports) {
  napi_value native_component_value = nullptr;
  if (napi_get_named_property(env, exports, OH_NATIVE_XCOMPONENT_OBJ,
                              &native_component_value) != napi_ok) {
    WVLOG_W("AuraShell native XComponent export is unavailable");
    return;
  }

  OH_NativeXComponent* native_component = nullptr;
  if (napi_unwrap(env, native_component_value,
                  reinterpret_cast<void**>(&native_component)) != napi_ok ||
      !native_component) {
    WVLOG_E("AuraShell failed to unwrap native XComponent");
    return;
  }

  const int32_t result = OH_NativeXComponent_RegisterCallback(
      native_component, &g_native_xcomponent_callbacks);
  if (result != OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    WVLOG_E(
        "AuraShell failed to register XComponent callbacks result=%{public}d",
        result);
  }

  const int32_t mouse_result = OH_NativeXComponent_RegisterMouseEventCallback(
      native_component, &g_native_mouse_callbacks);
  if (mouse_result != OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    WVLOG_E(
        "AuraShell failed to register XComponent mouse callbacks "
        "result=%{public}d",
        mouse_result);
  }

  const int32_t focus_result = OH_NativeXComponent_RegisterFocusEventCallback(
      native_component, NativeFocusEvent);
  if (focus_result != OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    WVLOG_E(
        "AuraShell failed to register XComponent focus callback "
        "result=%{public}d",
        focus_result);
  }

  const int32_t blur_result = OH_NativeXComponent_RegisterBlurEventCallback(
      native_component, NativeBlurEvent);
  if (blur_result != OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    WVLOG_E(
        "AuraShell failed to register XComponent blur callback "
        "result=%{public}d",
        blur_result);
  }

  const int32_t key_result =
      OH_NativeXComponent_RegisterKeyEventCallbackWithResult(
          native_component, NativeDispatchKeyEvent);
  if (key_result != OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    WVLOG_E(
        "AuraShell failed to register XComponent key callback "
        "result=%{public}d",
        key_result);
  }

  const int32_t keyboard_result =
      OH_NativeXComponent_SetNeedSoftKeyboard(native_component, true);
  if (keyboard_result != OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    WVLOG_W(
        "AuraShell failed to enable the XComponent soft keyboard "
        "result=%{public}d",
        keyboard_result);
  }

  const int32_t axis_result = OH_NativeXComponent_RegisterUIInputEventCallback(
      native_component, NativeDispatchAxisEvent, ARKUI_UIINPUTEVENT_TYPE_AXIS);
  if (axis_result == OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
    g_has_native_axis_callback.store(true, std::memory_order_relaxed);
  } else {
    WVLOG_W(
        "AuraShell failed to register XComponent axis callback "
        "result=%{public}d",
        axis_result);
  }
}

std::string ReadString(napi_env env, napi_value value) {
  size_t size = 0;
  napi_get_value_string_utf8(env, value, nullptr, 0, &size);
  std::vector<char> buffer(size + 1, '\0');
  napi_get_value_string_utf8(env, value, buffer.data(), buffer.size(), &size);
  return std::string(buffer.data(), size);
}

double ReadNumber(napi_env env, napi_value value) {
  double number = 0.0;
  napi_get_value_double(env, value, &number);
  return number;
}

bool ReadBool(napi_env env, napi_value value) {
  bool boolean_value = false;
  napi_get_value_bool(env, value, &boolean_value);
  return boolean_value;
}

napi_value MakeUndefined(napi_env env) {
  napi_value result = nullptr;
  napi_get_undefined(env, &result);
  return result;
}

napi_value MakeBoolean(napi_env env, bool value) {
  napi_value result = nullptr;
  napi_get_boolean(env, value, &result);
  return result;
}

void ReadStringField(const base::DictValue& dict,
                     const std::string& key,
                     std::string* out) {
  const std::string* value = dict.FindString(key);
  if (value && !value->empty()) {
    *out = *value;
  }
}

void ReadPositiveNumberField(const base::DictValue& dict,
                             const std::string& key,
                             double* out) {
  const base::Value* value = dict.Find(key);
  if (!value) {
    return;
  }
  const double number = value->is_int() ? static_cast<double>(value->GetInt())
                                        : value->GetIfDouble().value_or(0.0);
  if (number > 0.0) {
    *out = number;
  }
}

void ReadNonNegativeIntegerField(const base::DictValue& dict,
                                 const std::string& key,
                                 int64_t* out) {
  const base::Value* value = dict.Find(key);
  if (!value) {
    return;
  }
  const double number = value->is_int() ? static_cast<double>(value->GetInt())
                                        : value->GetIfDouble().value_or(-1.0);
  if (number >= 0.0) {
    *out = static_cast<int64_t>(number);
  }
}

// A startup option naming who draws a piece of UI, passed on to Chromium as
// --<switch_name>=shell|native. Other values are ignored.
void ReadUiOwnerSwitch(const base::DictValue& dict,
                       const std::string& key,
                       const std::string& switch_name,
                       std::vector<AuraAdditionalSwitch>* switches) {
  const std::string* value = dict.FindString(key);
  if (value && (*value == "shell" || *value == "native")) {
    switches->push_back({switch_name, *value});
  }
}

AuraStartupConfig ParseStartupConfig(const std::string& config_json) {
  AuraStartupConfig config;
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(config_json, base::JSON_PARSE_RFC);
  if (!parsed) {
    WVLOG_W("AuraShell startup config is not valid JSON, using defaults");
    return config;
  }

  const base::DictValue& dict = *parsed;
  ReadStringField(dict, "startUrl", &config.start_url);
  ReadStringField(dict, "uiProfile", &config.ui_profile);
  ReadStringField(dict, "uiFamily", &config.ui_family);
  ReadStringField(dict, "browserChrome", &config.browser_chrome);
  ReadStringField(dict, "shellUiMenuLabel", &config.shell_ui_menu_label);
  ReadStringField(dict, "productName", &config.product_name);
  ReadStringField(dict, "windowMode", &config.window_mode);
  ReadStringField(dict, "deviceClass", &config.device_class);
  ReadStringField(dict, "marketName", &config.market_name);
  ReadStringField(dict, "productModel", &config.product_model);
  ReadStringField(dict, "userDataDir", &config.user_data_dir);
  ReadStringField(dict, "printOutputDir", &config.print_output_dir);
  ReadStringField(dict, "resourcesDir", &config.resources_dir);
  ReadStringField(dict, "applicationLocale", &config.application_locale);
  ReadStringField(dict, "colorScheme", &config.color_scheme);
  ReadPositiveNumberField(dict, "displayWidth", &config.display_width);
  ReadPositiveNumberField(dict, "displayHeight", &config.display_height);
  ReadPositiveNumberField(dict, "displayDensity", &config.display_density);
  std::optional<bool> is_foldable = dict.FindBool("isFoldable");
  if (is_foldable.has_value()) {
    config.is_foldable = *is_foldable;
  }
  int64_t fold_status = -1;
  ReadNonNegativeIntegerField(dict, "foldStatus", &fold_status);
  if (fold_status <= std::numeric_limits<int>::max()) {
    config.fold_status = static_cast<int>(fold_status);
  }
  int64_t icu_data_fd = -1;
  ReadNonNegativeIntegerField(dict, "icuDataFd", &icu_data_fd);
  if (icu_data_fd <= std::numeric_limits<int>::max()) {
    config.icu_data_fd = static_cast<int>(icu_data_fd);
  }
  ReadNonNegativeIntegerField(dict, "icuDataOffset", &config.icu_data_offset);
  ReadNonNegativeIntegerField(dict, "icuDataLength", &config.icu_data_length);

  if (const base::ListValue* switches = dict.FindList("additionalSwitches")) {
    for (const base::Value& entry : *switches) {
      const base::DictValue* item = entry.GetIfDict();
      const std::string* key = item ? item->FindString("key") : nullptr;
      if (!key) {
        continue;
      }
      const std::string* value = item->FindString("value");
      config.additional_switches.push_back(
          {*key, value ? *value : std::string()});
    }
  }

  // Who draws long-press menus and download UI: "shell" (the ArkUI shell) or
  // "native" (Chromium's own). Absent, phones use the shell; see
  // chrome/browser/ui/ohos/shell_context_menu_ohos.h and
  // shell_downloads_ohos.h.
  ReadUiOwnerSwitch(dict, "contextMenu", "ohos-context-menu",
                    &config.additional_switches);
  ReadUiOwnerSwitch(dict, "downloadUi", "ohos-download-ui",
                    &config.additional_switches);
  // The surfaces the shell has taken over, as a comma-separated list. Hiding
  // the frame says nothing about these: a shell adopts them one at a time and
  // Chromium keeps drawing the rest.
  if (const base::ListValue* surfaces = dict.FindList("shellSurfaces")) {
    std::vector<std::string> names;
    for (const base::Value& value : *surfaces) {
      if (const std::string* name = value.GetIfString();
          name && !name->empty()) {
        names.push_back(*name);
      }
    }
    if (!names.empty()) {
      config.additional_switches.push_back(
          {"ohos-shell-surfaces", base::JoinString(names, ",")});
    }
  }
  // Where downloads go: the shell's Download/<bundle> directory, as the URI
  // DocumentViewPicker returned. The engine turns it into a path.
  if (const std::string* directory = dict.FindString("downloadDirectoryUri");
      directory && !directory->empty()) {
    config.additional_switches.push_back({"ohos-download-dir", *directory});
  }

  if (dict.FindBool("enableVideoOverlays").value_or(false)) {
    config.additional_switches.push_back({"ohos-video-overlays", ""});
  }
  config.experimental_phone_fork =
      dict.FindBool("experimentalPhoneFork").value_or(false);
  config.gpu_rasterization = dict.FindBool("gpuRasterization");
  config.gpu_compositing = dict.FindBool("gpuCompositing");
  if (std::optional<bool> show_frame_rate = dict.FindBool("showFrameRate")) {
    config.show_frame_rate = *show_frame_rate;
  }
  if (const std::string* angle_backend = dict.FindString("angleBackend")) {
    config.angle_backend = *angle_backend;
  }
  if (const std::string* gpu_process = dict.FindString("gpuProcess")) {
    config.gpu_process = *gpu_process;
  }
  if (const std::string* skia_backend = dict.FindString("skiaBackend")) {
    config.skia_backend = *skia_backend;
  }

  ReadStringField(dict, "vulkanOutputMode", &config.vulkan_output_mode);
  config.vulkan_hdr_white_nits =
      dict.FindDouble("vulkanHdrWhiteNits").value_or(0);
  config.vulkan_hdr_peak_nits =
      dict.FindDouble("vulkanHdrPeakNits").value_or(0);

  config.jit_compatibility = dict.FindBool("jitCompatibility").value_or(false);
  std::optional<bool> jitless = dict.FindBool("jitless");
  if (jitless.has_value()) {
    config.jitless = *jitless;
  }

  std::optional<bool> fullscreen_requested =
      dict.FindBool("fullscreenRequested");
  if (fullscreen_requested.has_value()) {
    config.fullscreen_requested = *fullscreen_requested;
  }

  if (config.start_url.empty()) {
    config.start_url = kChromiumHomeUrl;
  }
  if (config.ui_family.empty()) {
    config.ui_family = kDefaultUiFamily;
  }
  if (config.color_scheme != "dark") {
    config.color_scheme = "light";
  }
  return config;
}

HostPtr EnsureHost(const std::string& component_id) {
  std::lock_guard<std::mutex> lock(HostsMutex());
  HostMap& hosts = Hosts();
  auto it = hosts.find(component_id);
  if (it == hosts.end()) {
    it = hosts
             .emplace(component_id,
                      std::make_shared<OhosAuraShellHost>(component_id))
             .first;
  }
  if (g_has_native_axis_callback.load(std::memory_order_relaxed)) {
    it->second->SetHasNativeAxisCallback(true);
  }
  return it->second;
}

HostPtr FindHost(const std::string& component_id) {
  std::lock_guard<std::mutex> lock(HostsMutex());
  HostMap& hosts = Hosts();
  auto it = hosts.find(component_id);
  return it == hosts.end() ? nullptr : it->second;
}

HostPtr TakeHost(const std::string& component_id) {
  std::lock_guard<std::mutex> lock(HostsMutex());
  HostMap& hosts = Hosts();
  auto node = hosts.extract(component_id);
  return node.empty() ? nullptr : std::move(node.mapped());
}

napi_value UpdateDisplayBrightness(napi_env env, napi_callback_info info) {
  size_t argc = 4;
  napi_value args[4] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  double values[4] = {};
  // First report for each outcome only. Brightness events may arrive at the
  // display refresh rate; neither normal updates nor rejected events spam logs.
  static std::atomic<uint32_t> reported{0};
  const auto report = [&](uint32_t outcome, const char* reason, int argument) {
    if (reported.fetch_or(outcome) & outcome)
      return;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0xc233, "AuraShell",
                 "OHOS brightness NAPI: %{public}s argument=%{public}d "
                 "argc=%{public}zu display=%{public}g sdr_nits=%{public}g "
                 "current_headroom=%{public}g max_headroom=%{public}g",
                 reason, argument, argc, values[0], values[1], values[2],
                 values[3]);
  };
  if (argc != 4) {
    report(1, "rejected-argument-count", -1);
    return MakeUndefined(env);
  }
  for (size_t i = 0; i < 4; ++i) {
    if (napi_get_value_double(env, args[i], &values[i]) != napi_ok) {
      report(2u << i, "rejected-non-number", static_cast<int>(i));
      return MakeUndefined(env);
    }
  }
  // Default display IDs from the JS API are exact nonnegative integers.
  if (!std::isfinite(values[0]) || values[0] < 0 ||
      values[0] > 9007199254740991.0) {
    report(32, "rejected-display-id", 0);
    return MakeUndefined(env);
  }
  auto brightness = ui::MakeOhosDisplayBrightness(
      static_cast<uint64_t>(values[0]), values[1], values[2], values[3]);
  report(brightness ? 64 : 128,
         brightness ? "accepted" : "cleared-invalid-luminance", -1);
  ui::UpdateOhosDisplayBrightness(brightness);
  return MakeUndefined(env);
}

napi_value Initialize(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value args[3] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  const AuraStartupConfig config = ParseStartupConfig(ReadString(env, args[1]));
  if (argc >= 3) {
    RegisterWindowActionFunction(env, component_id, args[2]);
  }

  EnsureHost(component_id)->Initialize(config);
  return MakeUndefined(env);
}

napi_value OnSurfaceCreated(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 1) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  EnsureHost(component_id)->OnSurfaceCreated();
  return MakeUndefined(env);
}

napi_value OnSurfaceChanged(napi_env env, napi_callback_info info) {
  size_t argc = 6;
  napi_value args[6] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 6) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  if (host) {
    host->OnSurfaceChanged(ReadNumber(env, args[1]), ReadNumber(env, args[2]),
                           ReadNumber(env, args[3]), ReadNumber(env, args[4]),
                           ReadNumber(env, args[5]));
  }
  return MakeUndefined(env);
}

napi_value OnSurfaceDestroyed(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 1) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  ohos_accessibility::UnregisterProvider(component_id, nullptr);
  if (HostPtr host = FindHost(component_id)) {
    host->OnSurfaceDestroyed();
  }
  return MakeUndefined(env);
}

napi_value OnVisibilityChanged(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  if (host) {
    host->OnVisibilityChanged(ReadBool(env, args[1]));
  }
  return MakeUndefined(env);
}

napi_value AttachOverlayContent(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  const auto* api = ui::GetOhosOverlayApi();
  ArkUI_NodeContentHandle content = nullptr;
  uv_loop_s* loop = nullptr;
  if (argc != 2 || !api ||
      OH_ArkUI_GetNodeContentFromNapiValue(env, args[1], &content) != 0 ||
      napi_get_uv_event_loop(env, &loop) != napi_ok)
    return MakeUndefined(env);
  struct Owner {
    napi_env env;
    napi_ref ref;
    std::string component_id;
  };
  auto owner = std::make_unique<Owner>();
  owner->env = env;
  owner->component_id = ReadString(env, args[0]);
  if (napi_create_reference(env, args[1], 1, &owner->ref) != napi_ok)
    return MakeUndefined(env);
  if (api->attach(OHOS_OVERLAY_BRIDGE_VERSION, ReadString(env, args[0]).c_str(),
                  content, loop, owner.get(), [](void* data) {
                    std::unique_ptr<Owner> owner(static_cast<Owner*>(data));
                    ui::SetOhosVerifiedOverlayOutput(
                        ui::GetOhosAcceleratedWidgetForNativeSurface(
                            owner->component_id),
                        false);
                    napi_delete_reference(owner->env, owner->ref);
                  }))
    owner.release();
  else
    napi_delete_reference(env, owner->ref);
  return MakeUndefined(env);
}
napi_value DetachOverlayContent(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (const auto* api = ui::GetOhosOverlayApi(); api && argc == 1)
    api->detach(ReadString(env, args[0]).c_str());
  return MakeUndefined(env);
}

napi_value OnFocusChanged(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  if (host) {
    host->OnFocusChanged(ReadBool(env, args[1]));
  }
  return MakeUndefined(env);
}

napi_value OnThemeFontChanged(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  const std::string font_id = ReadString(env, args[1]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  if (host) {
    host->OnThemeFontChanged(font_id);
  }
  return MakeUndefined(env);
}

napi_value OnWindowIdChanged(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value args[3] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  const double value = ReadNumber(env, args[1]);
  if (value > 0.0 &&
      value <= static_cast<double>(std::numeric_limits<int32_t>::max())) {
    // Only the primary window reports device-wide mode. A newly-created
    // child must not overwrite it while that child's window is initializing.
    if (component_id == "aura_shell" && argc >= 3) {
      chrome::ohos::UpdateAuraShellFreeWindowMode(ReadBool(env, args[2]));
    }
    const gfx::AcceleratedWidget widget =
        ui::GetOhosAcceleratedWidgetForNativeSurface(component_id);
    const int32_t previous_window_id =
        ui::GetOhosApplicationWindowIdForWidget(widget);
    ui::SetOhosApplicationWindowIdForNativeSurface(component_id,
                                                   static_cast<int32_t>(value));
    // OnWindowIdChanged follows the shell's getLastWindow() completion, so
    // restore cannot race an unset activeWindow. Do not force floating again
    // when size/focus notifications repeat for the same system window.
    if (widget != gfx::kNullAcceleratedWidget &&
        previous_window_id != static_cast<int32_t>(value)) {
      chrome::ohos::RestoreAuraShellPopupWindow(widget);
    }
  }
  return MakeUndefined(env);
}

napi_value DispatchPointerEvent(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  const std::string event_json = ReadString(env, args[1]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  if (host) {
    host->DispatchPointerEvent(event_json);
  }
  return MakeUndefined(env);
}

napi_value DispatchKeyEvent(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeBoolean(env, false);
  }

  const std::string component_id = ReadString(env, args[0]);
  const std::string event_json = ReadString(env, args[1]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  return MakeBoolean(env, host ? host->DispatchKeyEvent(event_json) : false);
}

napi_value Navigate(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  const std::string url = ReadString(env, args[1]);
  HostPtr host = IsAuxiliaryComponentId(component_id)
                     ? FindHost(component_id)
                     : EnsureHost(component_id);
  if (host) {
    host->Navigate(url);
  }
  return MakeUndefined(env);
}

napi_value SetBrowserEventCallback(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  RegisterBrowserEventFunction(env, ReadString(env, args[0]), args[1]);
  return MakeUndefined(env);
}

// ArkTS-only HarmonyOS services (TTS, notifications, shape detection,
// biometrics, orientation) share one channel; see system_service_ohos.h.
std::optional<std::string> DispatchSystemServiceRequest(
    const std::string& target_component_id,
    const std::string& request_json) {
  std::lock_guard<std::mutex> lock(SystemServiceFunctionsMutex());
  napi_threadsafe_function function = nullptr;
  std::string dispatched_id;
  if (!target_component_id.empty()) {
    auto target = SystemServiceFunctions().find(target_component_id);
    if (target != SystemServiceFunctions().end()) {
      function = target->second;
      dispatched_id = target->first;
    }
  }
  if (!function) {
    auto main = SystemServiceFunctions().find("aura_shell");
    if (main != SystemServiceFunctions().end()) {
      function = main->second;
      dispatched_id = main->first;
    } else if (!SystemServiceFunctions().empty()) {
      function = SystemServiceFunctions().begin()->second;
      dispatched_id = SystemServiceFunctions().begin()->first;
    }
  }
  if (!function) {
    return std::nullopt;
  }
  auto request_copy = std::make_unique<std::string>(request_json);
  if (napi_call_threadsafe_function(function, request_copy.get(),
                                    napi_tsfn_nonblocking) == napi_ok) {
    request_copy.release();
    return dispatched_id;
  }
  WVLOG_W("AuraShell dropped a system service request");
  return std::nullopt;
}

void RegisterSystemServiceFunction(napi_env env,
                                   const std::string& component_id,
                                   napi_value callback) {
  napi_valuetype callback_type = napi_undefined;
  if (napi_typeof(env, callback, &callback_type) != napi_ok ||
      callback_type != napi_function) {
    WVLOG_E("AuraShell system service handler is not a function");
    return;
  }

  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumAuraSystemService", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function function = nullptr;
  if (napi_create_threadsafe_function(
          env, callback, nullptr, resource_name, 0, 1, nullptr, nullptr,
          nullptr, CallJsBrowserEvent, &function) != napi_ok) {
    WVLOG_E("AuraShell failed to create the system service bridge");
    return;
  }
  napi_unref_threadsafe_function(env, function);
  napi_threadsafe_function previous = nullptr;
  {
    std::lock_guard<std::mutex> lock(SystemServiceFunctionsMutex());
    auto [it, inserted] =
        SystemServiceFunctions().emplace(component_id, function);
    if (!inserted) {
      previous = it->second;
      it->second = function;
    }
  }
  if (previous) {
    napi_release_threadsafe_function(previous, napi_tsfn_abort);
  }
  ohos_system_service::SetDispatcher(
      base::BindRepeating(&DispatchSystemServiceRequest));
}

void ReleaseSystemServiceFunction(const std::string& component_id) {
  bool callbacks_remain = false;
  napi_threadsafe_function released = nullptr;
  {
    std::lock_guard<std::mutex> lock(SystemServiceFunctionsMutex());
    auto it = SystemServiceFunctions().find(component_id);
    if (it != SystemServiceFunctions().end()) {
      released = it->second;
      SystemServiceFunctions().erase(it);
    }
    callbacks_remain = !SystemServiceFunctions().empty();
  }
  if (released) {
    napi_release_threadsafe_function(released, napi_tsfn_abort);
  }
  ohos_system_service::FailCallsForComponent(component_id);
  if (!callbacks_remain) {
    ohos_system_service::SetDispatcher(ohos_system_service::Dispatcher());
  }
}

napi_value SetSystemServiceCallback(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  RegisterSystemServiceFunction(env, ReadString(env, args[0]), args[1]);
  return MakeUndefined(env);
}

napi_value CompleteSystemServiceMessage(napi_env env,
                                        napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  ohos_system_service::DeliverMessage(ReadString(env, args[1]));
  return MakeUndefined(env);
}

napi_value SetBluetoothEventCallback(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  RegisterBluetoothFunction(env, ReadString(env, args[0]), args[1]);
  return MakeUndefined(env);
}

napi_value CompleteBluetoothMessage(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  device::DispatchBluetoothMessageOhos(ReadString(env, args[1]));
  return MakeUndefined(env);
}

napi_value SetUsbEventCallback(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  RegisterUsbFunction(env, ReadString(env, args[0]), args[1]);
  return MakeUndefined(env);
}

napi_value CompleteUsbMessage(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  device::DispatchUsbMessageOhos(ReadString(env, args[1]));
  return MakeUndefined(env);
}

napi_value ExecuteBrowserCommand(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeBoolean(env, false);
  }

  const std::string component_id = ReadString(env, args[0]);
  const std::string command_json = ReadString(env, args[1]);
  if (IsAuxiliaryComponentId(component_id)) {
    HostPtr host = FindHost(component_id);
    const bool accepted =
        host ? host->ExecuteBrowserCommand(command_json)
             : GetOhosChromeMainRunner().ExecuteBrowserCommand(component_id,
                                                               command_json);
    return MakeBoolean(env, accepted);
  }
  return MakeBoolean(
      env, EnsureHost(component_id)->ExecuteBrowserCommand(command_json));
}

napi_value SetAuxiliaryWindowEventCallback(napi_env env,
                                           napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeUndefined(env);
  }
  RegisterAuxiliaryWindowEventFunction(env, ReadString(env, args[0]), args[1]);
  return MakeUndefined(env);
}

napi_value DismissAuxiliaryWindow(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 2) {
    return MakeBoolean(env, false);
  }

  const double widget_value = ReadNumber(env, args[1]);
  if (widget_value <= 0.0 ||
      widget_value > static_cast<double>(
                         std::numeric_limits<gfx::AcceleratedWidget>::max())) {
    return MakeBoolean(env, false);
  }
  return MakeBoolean(env,
                     ui::RequestCloseOhosLogicalWindow(
                         static_cast<gfx::AcceleratedWidget>(widget_value)));
}

napi_value Shutdown(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1] = {nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  if (argc < 1) {
    return MakeUndefined(env);
  }

  const std::string component_id = ReadString(env, args[0]);
  ohos_accessibility::UnregisterProvider(component_id, nullptr);
  HostPtr host = TakeHost(component_id);
  if (host) {
    host->Shutdown();
  }
  // XComponent hosts are transient during fold, rotation, and Ability window
  // recreation. Keep Chromium alive for the application process lifetime.
  ReleaseWindowActionFunction(component_id);
  ReleaseBrowserEventFunction(component_id);
  ReleaseAuxiliaryWindowEventFunction(component_id);
  ReleaseBluetoothFunction(component_id);
  ReleaseUsbFunction(component_id);
  ReleaseSystemServiceFunction(component_id);
  return MakeUndefined(env);
}

napi_value A11yNoopCallback(napi_env env, napi_callback_info info) {
  (void)info;
  return MakeUndefined(env);
}

void CallJsA11yEvent(napi_env env,
                     napi_value callback,
                     void* context,
                     void* data) {
  (void)callback;
  (void)context;
  std::unique_ptr<base::OnceClosure> task(
      static_cast<base::OnceClosure*>(data));
  if (!env || !task || !*task) {
    return;
  }
  std::move(*task).Run();
}

void EnsureA11yEventPoster(napi_env env) {
  static base::NoDestructor<std::mutex> tsfn_mutex;
  static napi_threadsafe_function g_a11y_tsfn = nullptr;
  std::lock_guard<std::mutex> lock(*tsfn_mutex);
  if (g_a11y_tsfn) {
    return;
  }
  napi_value noop_fn = nullptr;
  if (napi_create_function(env, "A11yDispatch", NAPI_AUTO_LENGTH,
                           A11yNoopCallback, nullptr, &noop_fn) != napi_ok ||
      !noop_fn) {
    return;
  }
  napi_value resource_name = nullptr;
  napi_create_string_utf8(env, "ChromiumA11yEvent", NAPI_AUTO_LENGTH,
                          &resource_name);
  napi_threadsafe_function tsfn = nullptr;
  if (napi_create_threadsafe_function(env, noop_fn, nullptr, resource_name, 0,
                                      1, nullptr, nullptr, nullptr,
                                      CallJsA11yEvent, &tsfn) != napi_ok ||
      !tsfn) {
    return;
  }
  napi_unref_threadsafe_function(env, tsfn);
  g_a11y_tsfn = tsfn;
  ohos_accessibility::SetArkUiEventPoster(base::BindRepeating(
      [](base::OnceClosure task) {
        napi_threadsafe_function fn = nullptr;
        {
          std::lock_guard<std::mutex> inner_lock(*tsfn_mutex);
          fn = g_a11y_tsfn;
        }
        if (!fn) {
          return;
        }
        auto heap_task = std::make_unique<base::OnceClosure>(std::move(task));
        if (napi_call_threadsafe_function(fn, heap_task.get(),
                                          napi_tsfn_nonblocking) == napi_ok) {
          heap_task.release();
        }
      }));
}

}  // namespace

napi_value InitAuraShellNapi(napi_env env, napi_value exports) {
  RegisterNativeXComponentCallbacks(env, exports);
  EnsureA11yEventPoster(env);
  napi_property_descriptor desc[] = {
      {"AttachOverlayContent", nullptr, AttachOverlayContent, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"DetachOverlayContent", nullptr, DetachOverlayContent, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"UpdateDisplayBrightness", nullptr, UpdateDisplayBrightness, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"Initialize", nullptr, Initialize, nullptr, nullptr, nullptr,
       napi_default, nullptr},
      {"OnSurfaceCreated", nullptr, OnSurfaceCreated, nullptr, nullptr, nullptr,
       napi_default, nullptr},
      {"OnSurfaceChanged", nullptr, OnSurfaceChanged, nullptr, nullptr, nullptr,
       napi_default, nullptr},
      {"OnSurfaceDestroyed", nullptr, OnSurfaceDestroyed, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"OnVisibilityChanged", nullptr, OnVisibilityChanged, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"OnFocusChanged", nullptr, OnFocusChanged, nullptr, nullptr, nullptr,
       napi_default, nullptr},
      {"OnWindowIdChanged", nullptr, OnWindowIdChanged, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"OnThemeFontChanged", nullptr, OnThemeFontChanged, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"DispatchPointerEvent", nullptr, DispatchPointerEvent, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"DispatchKeyEvent", nullptr, DispatchKeyEvent, nullptr, nullptr, nullptr,
       napi_default, nullptr},
      {"Navigate", nullptr, Navigate, nullptr, nullptr, nullptr, napi_default,
       nullptr},
      {"SetBrowserEventCallback", nullptr, SetBrowserEventCallback, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"SetBluetoothEventCallback", nullptr, SetBluetoothEventCallback, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"CompleteBluetoothMessage", nullptr, CompleteBluetoothMessage, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"SetUsbEventCallback", nullptr, SetUsbEventCallback, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"CompleteUsbMessage", nullptr, CompleteUsbMessage, nullptr, nullptr,
       nullptr, napi_default, nullptr},
      {"SetSystemServiceCallback", nullptr, SetSystemServiceCallback, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"CompleteSystemServiceMessage", nullptr, CompleteSystemServiceMessage,
       nullptr, nullptr, nullptr, napi_default, nullptr},
      {"ExecuteBrowserCommand", nullptr, ExecuteBrowserCommand, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"SetAuxiliaryWindowEventCallback", nullptr,
       SetAuxiliaryWindowEventCallback, nullptr, nullptr, nullptr, napi_default,
       nullptr},
      {"DismissAuxiliaryWindow", nullptr, DismissAuxiliaryWindow, nullptr,
       nullptr, nullptr, napi_default, nullptr},
      {"Shutdown", nullptr, Shutdown, nullptr, nullptr, nullptr, napi_default,
       nullptr},
  };
  napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
  return exports;
}

}  // namespace ohos_nweb

// Starts Chromium without a window for embedders that only need browser
// services. Startup failures after the runtime thread starts go to hilog.
extern "C" __attribute__((visibility("default"))) bool
ChromiumHarmonyOSStartHeadless(const char* config_json) {
  if (!config_json) {
    return false;
  }
  ohos_nweb::AuraStartupConfig config =
      ohos_nweb::ParseStartupConfig(config_json);
  config.headless = true;
  return ohos_nweb::GetOhosChromeMainRunner().EnsureStarted(config);
}

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
  return ohos_nweb::InitAuraShellNapi(env, exports);
}
EXTERN_C_END

static napi_module webEngineModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "web_engine",
    .nm_priv = ((void*)0),
    .reserved = {0},
};

extern "C" __attribute__((constructor, visibility("default"))) void
RegisterWebEngineModule(void) {
  napi_module_register(&webEngineModule);
}
