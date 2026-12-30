// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/ozone/platform/ohos/ohos_input_method.h"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "ui/base/ime/composition_text.h"
#include "ui/base/ime/ime_text_span.h"
#include "ui/base/ime/ohos_text_input_action.h"  // nogncheck
#include "ui/base/ime/text_input_client.h"
#include "ui/base/ime/text_input_mode.h"
#include "ui/base/ime/text_input_type.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/range/range.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"

namespace ui {
namespace {

constexpr size_t kMaximumImeTextLength = 8192;

struct ProxySnapshot {
  InputMethod_TextInputType input_type = IME_TEXT_INPUT_TYPE_TEXT;
  InputMethod_EnterKeyType enter_key_type = IME_ENTER_KEY_UNSPECIFIED;
  std::u16string text;
  size_t text_range_start = 0;
  int32_t selection_start = 0;
  int32_t selection_end = 0;
  int32_t window_id = 0;
};

struct ProxyEntry {
  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  base::WeakPtr<OhosInputMethod> input_method;
  ProxySnapshot snapshot;
};

class ProxyRegistry {
 public:
  void Register(InputMethod_TextEditorProxy* proxy, ProxyEntry entry) {
    base::AutoLock lock(lock_);
    entries_[proxy] = std::move(entry);
    active_proxy_ = proxy;
  }

  void Unregister(InputMethod_TextEditorProxy* proxy) {
    base::AutoLock lock(lock_);
    entries_.erase(proxy);
    if (active_proxy_ == proxy) {
      active_proxy_ = nullptr;
    }
  }

  bool IsActive(InputMethod_TextEditorProxy* proxy) {
    base::AutoLock lock(lock_);
    return proxy != nullptr && active_proxy_ == proxy;
  }

  void UpdateSnapshot(InputMethod_TextEditorProxy* proxy,
                      ProxySnapshot snapshot) {
    base::AutoLock lock(lock_);
    auto entry = entries_.find(proxy);
    if (entry != entries_.end()) {
      entry->second.snapshot = std::move(snapshot);
    }
  }

  std::optional<ProxyEntry> Lookup(InputMethod_TextEditorProxy* proxy) {
    base::AutoLock lock(lock_);
    if (!proxy || proxy != active_proxy_) {
      return std::nullopt;
    }
    auto entry = entries_.find(proxy);
    if (entry == entries_.end()) {
      return std::nullopt;
    }
    return entry->second;
  }

 private:
  base::Lock lock_;
  std::map<InputMethod_TextEditorProxy*, ProxyEntry> entries_ GUARDED_BY(lock_);
  InputMethod_TextEditorProxy* active_proxy_ GUARDED_BY(lock_) = nullptr;
};

ProxyRegistry& GetProxyRegistry() {
  static base::NoDestructor<ProxyRegistry> registry;
  return *registry;
}

void PostToInputMethod(InputMethod_TextEditorProxy* proxy,
                       base::OnceCallback<void(OhosInputMethod*)> callback) {
  std::optional<ProxyEntry> entry = GetProxyRegistry().Lookup(proxy);
  if (!entry || !entry->task_runner) {
    return;
  }

  entry->task_runner->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<OhosInputMethod> input_method,
                        base::OnceCallback<void(OhosInputMethod*)> callback) {
                       if (input_method) {
                         std::move(callback).Run(input_method.get());
                       }
                     },
                     entry->input_method, std::move(callback)));
}

// What a field is for, from its autocomplete tokens. Set by Blink's
// InputMethodController::TextInputFlags() on OHOS only
// (patches/ohos-autocomplete-hints.patch); the values must match. The
// field's enterkeyhint rides above them, at 1 << 28
// (ui/base/ime/ohos_text_input_action.h).
constexpr int kOhosAutocompleteUsername = 1 << 24;
constexpr int kOhosAutocompleteNewPassword = 1 << 25;
constexpr int kOhosAutocompleteOneTimeCode = 1 << 26;

InputMethod_TextInputType ToOhosInputType(TextInputType type);

// The keyboard HarmonyOS should show. Password Vault fills and saves only
// when it sees a user-name field next to a password field, and offers a
// strong password only for a new-password one.
InputMethod_TextInputType ToOhosInputType(TextInputType type,
                                          int flags,
                                          TextInputMode mode) {
  if (type == TEXT_INPUT_TYPE_PASSWORD &&
      (flags & kOhosAutocompleteNewPassword)) {
    return IME_TEXT_INPUT_TYPE_NEW_PASSWORD;
  }
  if ((type == TEXT_INPUT_TYPE_TEXT || type == TEXT_INPUT_TYPE_EMAIL) &&
      (flags & kOhosAutocompleteUsername)) {
    return IME_TEXT_INPUT_TYPE_USER_NAME;
  }
  if ((type == TEXT_INPUT_TYPE_TEXT || type == TEXT_INPUT_TYPE_NUMBER ||
       type == TEXT_INPUT_TYPE_TELEPHONE) &&
      (flags & kOhosAutocompleteOneTimeCode)) {
    return IME_TEXT_INPUT_TYPE_ONE_TIME_CODE;
  }
  // inputmode picks the keyboard for a field whose type does not: a code,
  // amount or phone number box is mostly <input type=text inputmode=numeric>,
  // and showed the full keyboard. As Android maps it; never for a password.
  if (type != TEXT_INPUT_TYPE_PASSWORD && type != TEXT_INPUT_TYPE_NONE) {
    switch (mode) {
      case TEXT_INPUT_MODE_NUMERIC:
        return IME_TEXT_INPUT_TYPE_NUMBER;
      case TEXT_INPUT_MODE_DECIMAL:
        return IME_TEXT_INPUT_TYPE_NUMBER_DECIMAL;
      case TEXT_INPUT_MODE_TEL:
        return IME_TEXT_INPUT_TYPE_PHONE;
      case TEXT_INPUT_MODE_EMAIL:
        return IME_TEXT_INPUT_TYPE_EMAIL_ADDRESS;
      case TEXT_INPUT_MODE_URL:
        return IME_TEXT_INPUT_TYPE_URL;
      case TEXT_INPUT_MODE_TEXT:
        return type == TEXT_INPUT_TYPE_TEXT_AREA ||
                       type == TEXT_INPUT_TYPE_CONTENT_EDITABLE
                   ? IME_TEXT_INPUT_TYPE_MULTILINE
                   : IME_TEXT_INPUT_TYPE_TEXT;
      default:
        break;
    }
  }
  return ToOhosInputType(type);
}

InputMethod_TextInputType ToOhosInputType(TextInputType type) {
  switch (type) {
    case TEXT_INPUT_TYPE_NONE:
      return IME_TEXT_INPUT_TYPE_NONE;
    case TEXT_INPUT_TYPE_PASSWORD:
      // What ArkUI's own TextInput sends for InputType.Password (both are 7):
      // the system's secure password keyboard. SCREEN_LOCK_PASSWORD is the
      // lock screen's own keyboard, which the IME draws as a translucent
      // overlay rather than its password keyboard.
      return IME_TEXT_INPUT_TYPE_VISIBLE_PASSWORD;
    case TEXT_INPUT_TYPE_EMAIL:
      return IME_TEXT_INPUT_TYPE_EMAIL_ADDRESS;
    case TEXT_INPUT_TYPE_NUMBER:
      return IME_TEXT_INPUT_TYPE_NUMBER_DECIMAL;
    case TEXT_INPUT_TYPE_TELEPHONE:
      return IME_TEXT_INPUT_TYPE_PHONE;
    case TEXT_INPUT_TYPE_URL:
      return IME_TEXT_INPUT_TYPE_URL;
    case TEXT_INPUT_TYPE_DATE:
    case TEXT_INPUT_TYPE_DATE_TIME:
    case TEXT_INPUT_TYPE_DATE_TIME_LOCAL:
    case TEXT_INPUT_TYPE_MONTH:
    case TEXT_INPUT_TYPE_TIME:
    case TEXT_INPUT_TYPE_WEEK:
    case TEXT_INPUT_TYPE_DATE_TIME_FIELD:
      return IME_TEXT_INPUT_TYPE_DATETIME;
    case TEXT_INPUT_TYPE_TEXT_AREA:
    case TEXT_INPUT_TYPE_CONTENT_EDITABLE:
      return IME_TEXT_INPUT_TYPE_MULTILINE;
    case TEXT_INPUT_TYPE_TEXT:
    case TEXT_INPUT_TYPE_SEARCH:
    case TEXT_INPUT_TYPE_NULL:
      return IME_TEXT_INPUT_TYPE_TEXT;
  }
}

// The page's enterkeyhint first, then what the field's mode and type imply.
InputMethod_EnterKeyType ToOhosEnterKeyType(TextInputType type,
                                            int flags,
                                            TextInputMode mode) {
  switch (UnpackOhosTextInputAction(flags)) {
    case TextInputAction::kEnter:
      return IME_ENTER_KEY_NEWLINE;
    case TextInputAction::kDone:
      return IME_ENTER_KEY_DONE;
    case TextInputAction::kGo:
      return IME_ENTER_KEY_GO;
    case TextInputAction::kNext:
      return IME_ENTER_KEY_NEXT;
    case TextInputAction::kPrevious:
      return IME_ENTER_KEY_PREVIOUS;
    case TextInputAction::kSearch:
      return IME_ENTER_KEY_SEARCH;
    case TextInputAction::kSend:
      return IME_ENTER_KEY_SEND;
    case TextInputAction::kDefault:
      break;
  }
  if (mode == TEXT_INPUT_MODE_SEARCH) {
    return IME_ENTER_KEY_SEARCH;
  }
  switch (type) {
    case TEXT_INPUT_TYPE_SEARCH:
      return IME_ENTER_KEY_SEARCH;
    case TEXT_INPUT_TYPE_TEXT_AREA:
    case TEXT_INPUT_TYPE_CONTENT_EDITABLE:
      return IME_ENTER_KEY_NEWLINE;
    default:
      return IME_ENTER_KEY_UNSPECIFIED;
  }
}

int32_t ClampToInt32(size_t value) {
  return static_cast<int32_t>(std::min(
      value, static_cast<size_t>(std::numeric_limits<int32_t>::max())));
}

void CopyTextForIme(const ProxySnapshot& snapshot,
                    bool left_of_cursor,
                    int32_t requested,
                    char16_t output[],
                    size_t* output_length) {
  if (!output_length || requested <= 0) {
    if (output_length) {
      *output_length = 0;
    }
    return;
  }

  const size_t min_sel = static_cast<size_t>(
      std::max(0, std::min(snapshot.selection_start, snapshot.selection_end)));
  const size_t max_sel = static_cast<size_t>(
      std::max(0, std::max(snapshot.selection_start, snapshot.selection_end)));
  const size_t left_cursor = std::min(min_sel, snapshot.text.size());
  const size_t right_cursor = std::min(max_sel, snapshot.text.size());
  const size_t count =
      left_of_cursor
          ? std::min(static_cast<size_t>(requested), left_cursor)
          : std::min(static_cast<size_t>(requested),
                     snapshot.text.size() - right_cursor);
  if (output && count > 0) {
    const size_t start = left_of_cursor ? left_cursor - count : right_cursor;
    std::copy_n(snapshot.text.data() + start, count, output);
  }
  *output_length = count;
}

}  // namespace

OhosInputMethod::OhosInputMethod(
    ImeKeyEventDispatcher* ime_key_event_dispatcher,
    gfx::AcceleratedWidget widget)
    : InputMethodMinimal(ime_key_event_dispatcher), widget_(widget) {}

OhosInputMethod::~OhosInputMethod() {
  Detach();
}

void OhosInputMethod::OnFocus() {
  InputMethodMinimal::OnFocus();
  focused_ = true;
  UpdateImeState();
}

void OhosInputMethod::OnBlur() {
  focused_ = false;
  Detach();
  InputMethodMinimal::OnBlur();
}

void OhosInputMethod::OnTextInputTypeChanged(TextInputClient* client) {
  InputMethodMinimal::OnTextInputTypeChanged(client);
  if (IsTextInputClientFocused(client)) {
    UpdateImeState();
  }
}

void OhosInputMethod::OnCaretBoundsChanged(const TextInputClient* client) {
  if (!IsTextInputClientFocused(client)) {
    return;
  }
  NotifyTextInputCaretBoundsChanged(client);
  RefreshTextSnapshot(true);
  NotifyCursorRect();
}

void OhosInputMethod::CancelComposition(const TextInputClient* client) {
  if (!IsTextInputClientFocused(client) || !client->HasCompositionText()) {
    return;
  }
  GetTextInputClient()->ClearCompositionText();
  RefreshTextSnapshot(true);
}

void OhosInputMethod::SetVirtualKeyboardVisibilityIfEnabled(
    bool should_show) {
  // Focus/type updates only connect the editor. Showing the keyboard requires
  // Blink's explicit tap/long-press request (or a native Views request), never
  // a stale pointer focus reason or a time window after an unrelated touch.
  TextInputClient* client = GetTextInputClient();
  if (should_show && (!focused_ || !client || IsTextInputTypeNone() ||
                      client->GetTextInputMode() == TEXT_INPUT_MODE_NONE)) {
    return;
  }
  InputMethodMinimal::SetVirtualKeyboardVisibilityIfEnabled(should_show);
  const bool was_attached = input_method_proxy_ != nullptr;
  if (should_show && !was_attached) {
    UpdateImeState();
  }
  InputMethod_ErrorCode result = IME_ERR_OK;
  if (input_method_proxy_) {
    result = should_show ? OH_InputMethodProxy_ShowKeyboard(input_method_proxy_)
                         : OH_InputMethodProxy_HideKeyboard(input_method_proxy_);
  }
  LOG(WARNING) << "OHOS IME: page asks to "
               << (should_show ? "show" : "hide")
               << " the keyboard, focused=" << focused_
               << " type=" << static_cast<int>(GetTextInputType())
               << " attached="
               << (was_attached          ? "yes"
                   : input_method_proxy_ ? "now"
                                         : "no")
               << " result=" << result;
}

void OhosInputMethod::OnDidChangeFocusedClient(TextInputClient* focused_before,
                                               TextInputClient* focused) {
  (void)focused_before;
  (void)focused;
  UpdateImeState();
}

bool OhosInputMethod::Attach() {
  text_editor_proxy_ = OH_TextEditorProxy_Create();
  if (!text_editor_proxy_) {
    LOG(ERROR) << "HarmonyOS IME failed to create text editor proxy";
    return false;
  }

  const bool callbacks_registered =
      OH_TextEditorProxy_SetGetTextConfigFunc(text_editor_proxy_,
                                              &GetTextConfig) == IME_ERR_OK &&
      OH_TextEditorProxy_SetInsertTextFunc(text_editor_proxy_, &InsertText) ==
          IME_ERR_OK &&
      OH_TextEditorProxy_SetDeleteForwardFunc(text_editor_proxy_,
                                              &DeleteForward) == IME_ERR_OK &&
      OH_TextEditorProxy_SetDeleteBackwardFunc(text_editor_proxy_,
                                               &DeleteBackward) == IME_ERR_OK &&
      OH_TextEditorProxy_SetSendKeyboardStatusFunc(
          text_editor_proxy_, &SendKeyboardStatus) == IME_ERR_OK &&
      OH_TextEditorProxy_SetSendEnterKeyFunc(text_editor_proxy_,
                                             &SendEnterKey) == IME_ERR_OK &&
      OH_TextEditorProxy_SetMoveCursorFunc(text_editor_proxy_, &MoveCursor) ==
          IME_ERR_OK &&
      OH_TextEditorProxy_SetHandleSetSelectionFunc(
          text_editor_proxy_, &HandleSetSelection) == IME_ERR_OK &&
      OH_TextEditorProxy_SetHandleExtendActionFunc(
          text_editor_proxy_, &HandleExtendAction) == IME_ERR_OK &&
      OH_TextEditorProxy_SetGetLeftTextOfCursorFunc(
          text_editor_proxy_, &GetLeftTextOfCursor) == IME_ERR_OK &&
      OH_TextEditorProxy_SetGetRightTextOfCursorFunc(
          text_editor_proxy_, &GetRightTextOfCursor) == IME_ERR_OK &&
      OH_TextEditorProxy_SetGetTextIndexAtCursorFunc(
          text_editor_proxy_, &GetTextIndexAtCursor) == IME_ERR_OK &&
      OH_TextEditorProxy_SetReceivePrivateCommandFunc(
          text_editor_proxy_, &ReceivePrivateCommand) == IME_ERR_OK &&
      OH_TextEditorProxy_SetSetPreviewTextFunc(text_editor_proxy_,
                                               &SetPreviewText) == IME_ERR_OK &&
      OH_TextEditorProxy_SetFinishTextPreviewFunc(
          text_editor_proxy_, &FinishTextPreview) == IME_ERR_OK;
  if (!callbacks_registered) {
    LOG(ERROR) << "HarmonyOS IME failed to register editor callbacks";
    OH_TextEditorProxy_Destroy(text_editor_proxy_);
    text_editor_proxy_ = nullptr;
    return false;
  }

  // BrowserBench and other pages move DOM focus without asking the user to
  // type. RenderWidgetHostViewAura's focus reason describes the view's last
  // pointer focus, not the newly focused DOM element. Never show on attach;
  // SetVirtualKeyboardVisibilityIfEnabled handles genuine keyboard requests.
  attach_options_ = OH_AttachOptions_CreateWithRequestKeyboardReason(
      false, IME_REQUEST_REASON_OTHER);
  if (!attach_options_) {
    LOG(ERROR) << "HarmonyOS IME failed to create attach options";
    OH_TextEditorProxy_Destroy(text_editor_proxy_);
    text_editor_proxy_ = nullptr;
    return false;
  }

  ProxySnapshot initial_snapshot;
  initial_snapshot.window_id = GetOhosApplicationWindowIdForWidget(widget_);
  GetProxyRegistry().Register(
      text_editor_proxy_, {base::SingleThreadTaskRunner::GetCurrentDefault(),
                           weak_factory_.GetWeakPtr(), initial_snapshot});
  RefreshTextSnapshot(false);

  const InputMethod_ErrorCode result = OH_InputMethodController_Attach(
      text_editor_proxy_, attach_options_, &input_method_proxy_);
  if (result != IME_ERR_OK || !input_method_proxy_) {
    LOG(ERROR) << "HarmonyOS IME attach failed result=" << result;
    GetProxyRegistry().Unregister(text_editor_proxy_);
    OH_AttachOptions_Destroy(attach_options_);
    OH_TextEditorProxy_Destroy(text_editor_proxy_);
    attach_options_ = nullptr;
    text_editor_proxy_ = nullptr;
    input_method_proxy_ = nullptr;
    return false;
  }

  LOG(INFO) << "HarmonyOS IME attached windowId="
            << GetOhosApplicationWindowIdForWidget(widget_)
            << " showKeyboard=false";
  OnInputMethodChanged();
  NotifyCursorRect();
  return true;
}

void OhosInputMethod::Detach() {
  if (!text_editor_proxy_) {
    return;
  }

  const bool was_active = GetProxyRegistry().IsActive(text_editor_proxy_);
  if (input_method_proxy_ && was_active) {
    const InputMethod_ErrorCode result =
        OH_InputMethodController_Detach(input_method_proxy_);
    if (result != IME_ERR_OK) {
      LOG(WARNING) << "HarmonyOS IME detach failed result=" << result;
    }
  }

  GetProxyRegistry().Unregister(text_editor_proxy_);
  if (attach_options_) {
    OH_AttachOptions_Destroy(attach_options_);
  }
  OH_TextEditorProxy_Destroy(text_editor_proxy_);
  input_method_proxy_ = nullptr;
  attach_options_ = nullptr;
  text_editor_proxy_ = nullptr;
  last_text_range_start_ = 0;
}

void OhosInputMethod::UpdateImeState() {
  if (!focused_ || IsTextInputTypeNone()) {
    Detach();
    return;
  }

  if (!input_method_proxy_ && !Attach()) {
    return;
  }

  RefreshTextSnapshot(true);
  const TextInputType type = GetTextInputType();
  const int flags =
      GetTextInputClient() ? GetTextInputClient()->GetTextInputFlags() : 0;
  const TextInputMode mode = GetTextInputClient()
                                 ? GetTextInputClient()->GetTextInputMode()
                                 : TEXT_INPUT_MODE_DEFAULT;
  const InputMethod_ErrorCode result =
      OH_InputMethodProxy_NotifyConfigurationChange(
          input_method_proxy_, ToOhosEnterKeyType(type, flags, mode),
          ToOhosInputType(type, flags, mode));
  if (result != IME_ERR_OK) {
    LOG(WARNING) << "HarmonyOS IME configuration update failed result="
                 << result;
  }
}

void OhosInputMethod::RefreshTextSnapshot(bool notify_input_method) {
  if (!text_editor_proxy_) {
    return;
  }

  ProxySnapshot snapshot;
  const TextInputType input_type = GetTextInputType();
  const TextInputMode input_mode = GetTextInputClient()
                                       ? GetTextInputClient()->GetTextInputMode()
                                       : TEXT_INPUT_MODE_DEFAULT;
  const int input_flags =
      GetTextInputClient() ? GetTextInputClient()->GetTextInputFlags() : 0;
  snapshot.input_type = ToOhosInputType(input_type, input_flags, input_mode);
  snapshot.enter_key_type =
      ToOhosEnterKeyType(input_type, input_flags, input_mode);
  snapshot.window_id = GetOhosApplicationWindowIdForWidget(widget_);

  TextInputClient* client = GetTextInputClient();
  gfx::Range text_range;
  gfx::Range selection_range;
  size_t sel_min = 0;
  size_t sel_max = 0;
  bool has_selection = false;
  if (client && client->GetEditableSelectionRange(&selection_range) &&
      selection_range.IsValid()) {
    sel_min = selection_range.GetMin();
    sel_max = selection_range.GetMax();
    has_selection = true;
  }
  if (client && client->GetTextRange(&text_range) && text_range.IsValid()) {
    const size_t range_start = text_range.GetMin();
    const size_t range_end = text_range.GetMax();
    size_t window_start = range_start;
    size_t window_end = range_end;
    if (range_end - range_start > kMaximumImeTextLength) {
      const size_t anchor =
          has_selection ? std::clamp(sel_max, range_start, range_end)
                        : range_start;
      const size_t half = kMaximumImeTextLength / 2;
      window_start = anchor > range_start + half
                         ? std::min(anchor - half, range_end - kMaximumImeTextLength)
                         : range_start;
      window_end = window_start + kMaximumImeTextLength;
    }
    const gfx::Range window_range(window_start, window_end);
    if (client->GetTextFromRange(window_range, &snapshot.text)) {
      snapshot.text_range_start = window_start;
    } else {
      snapshot.text.clear();
      snapshot.text_range_start = range_start;
    }
  } else {
    snapshot.text_range_start = 0;
  }
  last_text_range_start_ = snapshot.text_range_start;
  if (has_selection) {
    const size_t text_len = snapshot.text.size();
    const size_t rel_min =
        sel_min >= snapshot.text_range_start
            ? std::min(sel_min - snapshot.text_range_start, text_len)
            : 0;
    const size_t rel_max =
        sel_max >= snapshot.text_range_start
            ? std::min(sel_max - snapshot.text_range_start, text_len)
            : 0;
    snapshot.selection_start = ClampToInt32(rel_min);
    snapshot.selection_end = ClampToInt32(rel_max);
  }

  GetProxyRegistry().UpdateSnapshot(text_editor_proxy_, snapshot);
  if (!notify_input_method || !input_method_proxy_) {
    return;
  }

  const InputMethod_ErrorCode result =
      OH_InputMethodProxy_NotifySelectionChange(
          input_method_proxy_, snapshot.text.data(), snapshot.text.size(),
          snapshot.selection_start, snapshot.selection_end);
  if (result != IME_ERR_OK) {
    LOG(WARNING) << "HarmonyOS IME selection update failed result=" << result;
  }
}

void OhosInputMethod::NotifyCursorRect() {
  if (!input_method_proxy_ || !GetTextInputClient()) {
    return;
  }

  const gfx::Rect caret = GetTextInputClient()->GetCaretBounds();
  float density = 1.0f;
  if (const auto surface = GetOhosNativeSurface(widget_);
      surface && surface->density > 0.0f) {
    density = surface->density;
  } else if (std::optional<OhosDisplayMetrics> metrics =
                 GetOhosDisplayMetrics();
             metrics && metrics->density > 0.0f) {
    density = metrics->density;
  }
  InputMethod_CursorInfo* cursor_info =
      OH_CursorInfo_Create(caret.x() * density, caret.y() * density,
                           caret.width() * density, caret.height() * density);
  if (!cursor_info) {
    return;
  }
  OH_InputMethodProxy_NotifyCursorUpdate(input_method_proxy_, cursor_info);
  OH_CursorInfo_Destroy(cursor_info);
}

void OhosInputMethod::DispatchSyntheticKey(KeyboardCode key_code, int flags) {
  KeyEvent pressed(EventType::kKeyPressed, key_code, flags,
                   base::TimeTicks::Now());
  InputMethodMinimal::DispatchKeyEvent(&pressed);
  KeyEvent released(EventType::kKeyReleased, key_code, flags,
                    base::TimeTicks::Now());
  InputMethodMinimal::DispatchKeyEvent(&released);
}

void OhosInputMethod::DispatchImeEdit(
    base::OnceCallback<void(TextInputClient*)> edit) {
  TextInputClient* client = GetTextInputClient();
  if (IsTextInputTypeNone() || !client) {
    return;
  }

  // Like Chromium's Android IME, bracket committed text and deletion with
  // Process key events (229). Legacy forms often validate only on keyup.
  // Dispatch post-IME: InputMethodMinimal would also try to insert a character.
  const auto weak_this = weak_factory_.GetWeakPtr();
  KeyEvent pressed(EventType::kKeyPressed, VKEY_PROCESSKEY, 0);
  const auto pressed_details = DispatchKeyEventPostIME(&pressed);
  if (!weak_this || pressed_details.dispatcher_destroyed ||
      pressed_details.target_destroyed || GetTextInputClient() != client ||
      IsTextInputTypeNone()) {
    return;
  }

  std::move(edit).Run(client);
  if (!weak_this || GetTextInputClient() != client || IsTextInputTypeNone()) {
    return;
  }

  KeyEvent released(EventType::kKeyReleased, VKEY_PROCESSKEY, 0);
  const auto released_details = DispatchKeyEventPostIME(&released);
  if (!weak_this || released_details.dispatcher_destroyed ||
      released_details.target_destroyed || GetTextInputClient() != client ||
      IsTextInputTypeNone()) {
    return;
  }
  RefreshTextSnapshot(true);
  NotifyCursorRect();
}

void OhosInputMethod::HandleInsertText(std::u16string text) {
  if (text.empty()) {
    return;
  }
  DispatchImeEdit(base::BindOnce(
      [](std::u16string text, TextInputClient* client) {
        client->InsertText(
            text, TextInputClient::InsertTextCursorBehavior::kMoveCursorAfterText);
      },
      std::move(text)));
}

void OhosInputMethod::HandleDelete(size_t before, size_t after) {
  DispatchImeEdit(base::BindOnce(
      [](size_t before, size_t after, TextInputClient* client) {
        client->ExtendSelectionAndDelete(before, after);
      },
      before, after));
}

void OhosInputMethod::HandleEnterKey(InputMethod_EnterKeyType type) {
  const auto weak_this = weak_factory_.GetWeakPtr();
  switch (type) {
    case IME_ENTER_KEY_NEXT:
    case IME_ENTER_KEY_PREVIOUS: {
      if (TextInputClient* client = GetTextInputClient();
          client && client->HasCompositionText()) {
        client->ConfirmCompositionText(/*keep_selection=*/false);
        if (!weak_this) {
          return;
        }
      }
      DispatchSyntheticKey(
          VKEY_TAB, type == IME_ENTER_KEY_PREVIOUS ? EF_SHIFT_DOWN : 0);
      if (!weak_this) {
        return;
      }
      RefreshTextSnapshot(true);
      NotifyCursorRect();
      return;
    }
    case IME_ENTER_KEY_DONE: {
      DispatchSyntheticKey(VKEY_RETURN);
      if (!weak_this || !focused_ || IsTextInputTypeNone()) {
        return;
      }
      const TextInputType input_type = GetTextInputType();
      if (input_type != TEXT_INPUT_TYPE_TEXT_AREA &&
          input_type != TEXT_INPUT_TYPE_CONTENT_EDITABLE) {
        SetVirtualKeyboardVisibilityIfEnabled(false);
      }
      return;
    }
    case IME_ENTER_KEY_UNSPECIFIED:
    case IME_ENTER_KEY_NONE:
    case IME_ENTER_KEY_GO:
    case IME_ENTER_KEY_SEARCH:
    case IME_ENTER_KEY_SEND:
    case IME_ENTER_KEY_NEWLINE:
      DispatchSyntheticKey(VKEY_RETURN);
      return;
  }
  DispatchSyntheticKey(VKEY_RETURN);
}

void OhosInputMethod::HandleMoveCursor(InputMethod_Direction direction) {
  switch (direction) {
    case IME_DIRECTION_UP:
      DispatchSyntheticKey(VKEY_UP);
      break;
    case IME_DIRECTION_DOWN:
      DispatchSyntheticKey(VKEY_DOWN);
      break;
    case IME_DIRECTION_LEFT:
      DispatchSyntheticKey(VKEY_LEFT);
      break;
    case IME_DIRECTION_RIGHT:
      DispatchSyntheticKey(VKEY_RIGHT);
      break;
    case IME_DIRECTION_NONE:
      return;
  }
  RefreshTextSnapshot(true);
  NotifyCursorRect();
}

void OhosInputMethod::HandleSelection(int32_t start, int32_t end) {
  if (!GetTextInputClient() || start < 0 || end < 0) {
    return;
  }
  const auto [norm_start, norm_end] = std::minmax(start, end);
  GetTextInputClient()->SetEditableSelectionRange(gfx::Range(
      last_text_range_start_ + static_cast<size_t>(norm_start),
      last_text_range_start_ + static_cast<size_t>(norm_end)));
  RefreshTextSnapshot(true);
  NotifyCursorRect();
}

void OhosInputMethod::HandleExtend(InputMethod_ExtendAction action) {
  switch (action) {
    case IME_EXTEND_ACTION_SELECT_ALL: {
      gfx::Range text_range;
      if (GetTextInputClient() &&
          GetTextInputClient()->GetTextRange(&text_range) &&
          text_range.IsValid()) {
        GetTextInputClient()->SetEditableSelectionRange(text_range);
      }
      break;
    }
    case IME_EXTEND_ACTION_CUT:
      DispatchSyntheticKey(VKEY_X, EF_CONTROL_DOWN);
      break;
    case IME_EXTEND_ACTION_COPY:
      DispatchSyntheticKey(VKEY_C, EF_CONTROL_DOWN);
      break;
    case IME_EXTEND_ACTION_PASTE:
      DispatchSyntheticKey(VKEY_V, EF_CONTROL_DOWN);
      break;
  }
  RefreshTextSnapshot(true);
}

// `start` and `end` are not a selection inside `text`. They say which part
// of the field the preview replaces, in UTF-16 offsets from the start of the
// field (InputMethodEngine setPreviewText):
//   -1, -1        the whole current preview, or the cursor if there is none
//   start == end  nothing; `text` goes in at that offset
//   start != end  the field's text in [start, end)
// An English keyboard commits "hell" as typed, and picking the suggestion
// "Hello" asks for "Hello" over [0, 4). Taken as a selection inside the new
// preview, that range was ignored and "Hello" went in after "hell".
void OhosInputMethod::HandlePreviewText(std::u16string text,
                                        int32_t start,
                                        int32_t end) {
  TextInputClient* client = GetTextInputClient();
  if (!client || IsTextInputTypeNone()) {
    return;
  }
  const auto weak_this = weak_factory_.GetWeakPtr();
  CompositionText composition;
  if (start >= 0 && end >= 0) {
    const auto [norm_start, norm_end] = std::minmax(start, end);
    const gfx::Range target(
        last_text_range_start_ + static_cast<size_t>(norm_start),
        last_text_range_start_ + static_cast<size_t>(norm_end));
    gfx::Range current;
    std::u16string current_text;
    if (client->HasCompositionText() &&
        client->GetCompositionTextRange(&current) &&
        current.GetMin() <= target.GetMin() &&
        target.GetMax() <= current.GetMax() &&
        client->GetTextFromRange(current, &current_text) &&
        current_text.size() == current.length()) {
      // Inside the preview already showing: edit that preview in place, so
      // it stays one composition rather than being committed piecemeal.
      const size_t from = target.GetMin() - current.GetMin();
      current_text.replace(from, target.length(), text);
      composition.text = std::move(current_text);
      composition.selection = gfx::Range(from + text.size());
    } else {
      // Committed text: commit any preview first, then make the range the
      // selection, which a new composition replaces.
      if (client->HasCompositionText()) {
        client->ConfirmCompositionText(/*keep_selection=*/true);
        if (!weak_this || GetTextInputClient() != client ||
            IsTextInputTypeNone()) {
          return;
        }
      }
      client->SetEditableSelectionRange(target);
      if (!weak_this || GetTextInputClient() != client ||
          IsTextInputTypeNone()) {
        return;
      }
      composition.text = std::move(text);
      composition.selection = gfx::Range(composition.text.size());
    }
  } else {
    composition.text = std::move(text);
    composition.selection = gfx::Range(composition.text.size());
  }
  if (!composition.text.empty()) {
    composition.ime_text_spans.emplace_back(
        ImeTextSpan::Type::kComposition, 0, composition.text.size(),
        ImeTextSpan::Thickness::kThin);
  }
  client->SetCompositionText(composition);
  if (!weak_this || GetTextInputClient() != client || IsTextInputTypeNone()) {
    return;
  }
  RefreshTextSnapshot(true);
  NotifyCursorRect();
}

void OhosInputMethod::HandleFinishPreview() {
  if (!GetTextInputClient() || !GetTextInputClient()->HasCompositionText()) {
    return;
  }
  GetTextInputClient()->ConfirmCompositionText(false);
  RefreshTextSnapshot(true);
  NotifyCursorRect();
}

void OhosInputMethod::HandleKeyboardStatus(InputMethod_KeyboardStatus status) {
  if (status == IME_KEYBOARD_STATUS_HIDE) {
    InputMethodMinimal::SetVirtualKeyboardVisibilityIfEnabled(false);
  }
}

void OhosInputMethod::GetTextConfig(InputMethod_TextEditorProxy* proxy,
                                    InputMethod_TextConfig* config) {
  std::optional<ProxyEntry> entry = GetProxyRegistry().Lookup(proxy);
  if (!entry || !config) {
    return;
  }
  OH_TextConfig_SetInputType(config, entry->snapshot.input_type);
  OH_TextConfig_SetEnterKeyType(config, entry->snapshot.enter_key_type);
  OH_TextConfig_SetPreviewTextSupport(config, true);
  OH_TextConfig_SetSelection(config, entry->snapshot.selection_start,
                             entry->snapshot.selection_end);
  const int32_t window_id = entry->snapshot.window_id;
  if (window_id > 0) {
    OH_TextConfig_SetWindowId(config, window_id);
  }
}

void OhosInputMethod::InsertText(InputMethod_TextEditorProxy* proxy,
                                 const char16_t* text,
                                 size_t length) {
  if (!text || length == 0) {
    return;
  }
  std::u16string value(text, length);
  while (!value.empty() && value.back() == u'\0') {
    value.pop_back();
  }
  PostToInputMethod(
      proxy, base::BindOnce(
                 [](std::u16string value, OhosInputMethod* input_method) {
                   input_method->HandleInsertText(std::move(value));
                 },
                 std::move(value)));
}

void OhosInputMethod::DeleteForward(InputMethod_TextEditorProxy* proxy,
                                    int32_t length) {
  PostToInputMethod(proxy,
                    base::BindOnce(
                        [](size_t length, OhosInputMethod* input_method) {
                          input_method->HandleDelete(0, length);
                        },
                        static_cast<size_t>(std::max(length, 0))));
}

void OhosInputMethod::DeleteBackward(InputMethod_TextEditorProxy* proxy,
                                     int32_t length) {
  PostToInputMethod(proxy,
                    base::BindOnce(
                        [](size_t length, OhosInputMethod* input_method) {
                          input_method->HandleDelete(length, 0);
                        },
                        static_cast<size_t>(std::max(length, 0))));
}

void OhosInputMethod::SendKeyboardStatus(InputMethod_TextEditorProxy* proxy,
                                         InputMethod_KeyboardStatus status) {
  PostToInputMethod(proxy,
                    base::BindOnce(
                        [](InputMethod_KeyboardStatus status,
                           OhosInputMethod* input_method) {
                          input_method->HandleKeyboardStatus(status);
                        },
                        status));
}

void OhosInputMethod::SendEnterKey(InputMethod_TextEditorProxy* proxy,
                                   InputMethod_EnterKeyType type) {
  PostToInputMethod(proxy, base::BindOnce(
                               [](InputMethod_EnterKeyType type,
                                  OhosInputMethod* input_method) {
                                 input_method->HandleEnterKey(type);
                               },
                               type));
}

void OhosInputMethod::MoveCursor(InputMethod_TextEditorProxy* proxy,
                                 InputMethod_Direction direction) {
  PostToInputMethod(proxy, base::BindOnce(
                               [](InputMethod_Direction direction,
                                  OhosInputMethod* input_method) {
                                 input_method->HandleMoveCursor(direction);
                               },
                               direction));
}

void OhosInputMethod::HandleSetSelection(InputMethod_TextEditorProxy* proxy,
                                         int32_t start,
                                         int32_t end) {
  PostToInputMethod(
      proxy, base::BindOnce(
                 [](int32_t start, int32_t end, OhosInputMethod* input_method) {
                   input_method->HandleSelection(start, end);
                 },
                 start, end));
}

void OhosInputMethod::HandleExtendAction(InputMethod_TextEditorProxy* proxy,
                                         InputMethod_ExtendAction action) {
  PostToInputMethod(proxy, base::BindOnce(
                               [](InputMethod_ExtendAction action,
                                  OhosInputMethod* input_method) {
                                 input_method->HandleExtend(action);
                               },
                               action));
}

void OhosInputMethod::GetLeftTextOfCursor(InputMethod_TextEditorProxy* proxy,
                                          int32_t number,
                                          char16_t text[],
                                          size_t* length) {
  std::optional<ProxyEntry> entry = GetProxyRegistry().Lookup(proxy);
  if (!entry) {
    if (length) {
      *length = 0;
    }
    return;
  }
  CopyTextForIme(entry->snapshot, true, number, text, length);
}

void OhosInputMethod::GetRightTextOfCursor(InputMethod_TextEditorProxy* proxy,
                                           int32_t number,
                                           char16_t text[],
                                           size_t* length) {
  std::optional<ProxyEntry> entry = GetProxyRegistry().Lookup(proxy);
  if (!entry) {
    if (length) {
      *length = 0;
    }
    return;
  }
  CopyTextForIme(entry->snapshot, false, number, text, length);
}

int32_t OhosInputMethod::GetTextIndexAtCursor(
    InputMethod_TextEditorProxy* proxy) {
  std::optional<ProxyEntry> entry = GetProxyRegistry().Lookup(proxy);
  return entry ? entry->snapshot.selection_end : 0;
}

int32_t OhosInputMethod::ReceivePrivateCommand(
    InputMethod_TextEditorProxy* proxy,
    InputMethod_PrivateCommand* private_command[],
    size_t size) {
  (void)proxy;
  (void)private_command;
  (void)size;
  return 0;
}

int32_t OhosInputMethod::SetPreviewText(InputMethod_TextEditorProxy* proxy,
                                        const char16_t text[],
                                        size_t length,
                                        int32_t start,
                                        int32_t end) {
  if (!text && length > 0) {
    return IME_ERR_NULL_POINTER;
  }
  std::u16string preview = text ? std::u16string(text, length) : std::u16string();
  preview.erase(std::remove(preview.begin(), preview.end(), u'\0'),
                preview.end());
  PostToInputMethod(proxy, base::BindOnce(
                               [](std::u16string text, int32_t start,
                                  int32_t end, OhosInputMethod* input_method) {
                                 input_method->HandlePreviewText(
                                     std::move(text), start, end);
                               },
                               std::move(preview), start, end));
  return IME_ERR_OK;
}

void OhosInputMethod::FinishTextPreview(InputMethod_TextEditorProxy* proxy) {
  PostToInputMethod(proxy, base::BindOnce([](OhosInputMethod* input_method) {
                      input_method->HandleFinishPreview();
                    }));
}

}  // namespace ui
