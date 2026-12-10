#include "components/ohos_accessibility/accessibility_provider_ohos.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <utility>

#include <ace/xcomponent/native_interface_xcomponent.h>
#include <arkui/native_interface_accessibility.h>

#include "base/logging.h"
#include "base/no_destructor.h"

namespace ohos_accessibility {
namespace {

constexpr int32_t kSuccess = ARKUI_ACCESSIBILITY_NATIVE_RESULT_SUCCESSFUL;
constexpr int32_t kFailure = ARKUI_ACCESSIBILITY_NATIVE_RESULT_FAILED;

struct Provider {
  ArkUI_AccessibilityProvider* native = nullptr;
  void* window = nullptr;
  uint64_t generation = 0;
  std::string instance;
  bool requested = false;
  int64_t focused = -1;
  // Diagnostics: how many queries this provider has answered.
  int queries = 0;
  Snapshot snapshot;
  ActionCallback action;
};

std::mutex& Mutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

std::mutex& CallbackMutex() {
  static base::NoDestructor<std::mutex> mutex;
  return *mutex;
}

ArkUiEventPoster& EventPosterStorage() {
  static base::NoDestructor<ArkUiEventPoster> poster;
  return *poster;
}

ProviderQueriedCallback& QueriedCallbackStorage() {
  static base::NoDestructor<ProviderQueriedCallback> callback;
  return *callback;
}

std::map<std::string, Provider>& Providers() {
  static base::NoDestructor<std::map<std::string, Provider>> providers;
  return *providers;
}

void FlushEvents(std::vector<base::OnceClosure> events) {
  if (events.empty()) {
    return;
  }
  ArkUiEventPoster poster;
  {
    std::lock_guard lock(CallbackMutex());
    poster = EventPosterStorage();
  }
  for (base::OnceClosure& task : events) {
    if (poster) {
      poster.Run(std::move(task));
    } else {
      std::move(task).Run();
    }
  }
}

void NotifyProviderQueried(const std::string& component_id) {
  if (component_id.empty()) {
    return;
  }
  ProviderQueriedCallback callback;
  {
    std::lock_guard lock(CallbackMutex());
    callback = QueriedCallbackStorage();
  }
  if (callback) {
    callback.Run(component_id);
  }
}

Provider* Find(const char* instance, std::string* component_to_notify = nullptr) {
  if (!instance) {
    return nullptr;
  }
  for (auto& [component, provider] : Providers()) {
    if (provider.instance == instance) {
      if (component_to_notify &&
          (!provider.requested || provider.snapshot.nodes.size() <= 1)) {
        *component_to_notify = component;
      }
      provider.requested = true;
      return &provider;
    }
  }
  return nullptr;
}

const Node* GetNode(const Provider& provider, int64_t id) {
  if (id == -1) {
    id = provider.snapshot.root;
  }
  auto found = provider.snapshot.nodes.find(id);
  return found == provider.snapshot.nodes.end() ? nullptr : &found->second;
}

bool IsFocusableStop(int64_t root_id, const Node& node) {
  const bool meaningful = !node.name.empty() || !node.value.empty() ||
                          node.focusable || node.clickable || node.editable ||
                          node.checkable;
  return node.id != root_id && meaningful;
}

bool FillFields(int64_t root_id,
                int64_t focused_id,
                const Node& node,
                ArkUI_AccessibilityElementInfo* info) {
  if (!info) {
    return false;
  }
  OH_ArkUI_AccessibilityElementInfoSetElementId(info, node.id);
  OH_ArkUI_AccessibilityElementInfoSetParentId(info, node.parent);
  OH_ArkUI_AccessibilityElementInfoSetComponentType(info, node.role.c_str());
  OH_ArkUI_AccessibilityElementInfoSetAccessibilityText(info, node.name.c_str());
  // What the node says, where HarmonyOS's own components keep it: a text
  // field's value, and the label of anything else -- a link, a button, a
  // run of text. Readers and uitest read it from here. A password field's
  // value never leaves the engine.
  const std::string& contents =
      node.editable || !node.value.empty() ? node.value : node.name;
  OH_ArkUI_AccessibilityElementInfoSetContents(
      info, node.password ? "" : contents.c_str());
  OH_ArkUI_AccessibilityElementInfoSetAccessibilityDescription(
      info, node.description.c_str());
  std::vector<int64_t> children = node.children;
  if (!children.empty()) {
    OH_ArkUI_AccessibilityElementInfoSetChildNodeIds(
        info, static_cast<int32_t>(children.size()), children.data());
  }
  ArkUI_AccessibleRect rect = {node.bounds.x(), node.bounds.y(),
                              node.bounds.right(), node.bounds.bottom()};
  OH_ArkUI_AccessibilityElementInfoSetScreenRect(info, &rect);
  OH_ArkUI_AccessibilityElementInfoSetEnabled(info, node.enabled);
  OH_ArkUI_AccessibilityElementInfoSetVisible(info, node.visible);
  OH_ArkUI_AccessibilityElementInfoSetFocusable(info, node.focusable);
  OH_ArkUI_AccessibilityElementInfoSetFocused(info, node.focused);
  OH_ArkUI_AccessibilityElementInfoSetAccessibilityFocused(
      info, focused_id == node.id);
  OH_ArkUI_AccessibilityElementInfoSetEditable(info, node.editable);
  OH_ArkUI_AccessibilityElementInfoSetIsPassword(info, node.password);
  OH_ArkUI_AccessibilityElementInfoSetClickable(info, node.clickable);
  OH_ArkUI_AccessibilityElementInfoSetCheckable(info, node.checkable);
  OH_ArkUI_AccessibilityElementInfoSetChecked(info, node.checked);
  OH_ArkUI_AccessibilityElementInfoSetSelected(info, node.selected);
  OH_ArkUI_AccessibilityElementInfoSetScrollable(info, node.scrollable);
  // Only nodes a reader has something to say about or do with are stops of
  // their own; containers are not, but what is inside them still is.
  OH_ArkUI_AccessibilityElementInfoSetAccessibilityLevel(
      info, IsFocusableStop(root_id, node) ? "yes" : "no");
  std::vector<ArkUI_AccessibleAction> actions = {
      {ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_GAIN_ACCESSIBILITY_FOCUS, ""},
      {ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_CLEAR_ACCESSIBILITY_FOCUS, ""}};
  if (node.enabled && node.clickable) {
    actions.push_back({ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_CLICK, ""});
  }
  if (node.enabled && node.editable) {
    actions.push_back({ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SET_TEXT, ""});
  }
  if (node.scrollable) {
    actions.push_back({ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SCROLL_FORWARD, ""});
    actions.push_back({ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SCROLL_BACKWARD, ""});
  }
  OH_ArkUI_AccessibilityElementInfoSetOperationActions(
      info, static_cast<int32_t>(actions.size()), actions.data());
  return true;
}

bool Fill(const Provider& provider, const Node& node,
          ArkUI_AccessibilityElementInfo* info) {
  return FillFields(provider.snapshot.root, provider.focused, node, info);
}

void QueueEventForNode(const std::string& component_id,
                       uint64_t generation,
                       int64_t root_id,
                       int64_t focused_id,
                       Node node,
                       ArkUI_AccessibilityEventType type,
                       std::vector<base::OnceClosure>* out) {
  out->push_back(base::BindOnce(
      [](std::string component_id, uint64_t generation, int64_t root_id,
         int64_t focused_id, Node node, ArkUI_AccessibilityEventType type) {
        ArkUI_AccessibilityProvider* native = nullptr;
        {
          std::lock_guard lock(Mutex());
          auto found = Providers().find(component_id);
          if (found == Providers().end() ||
              found->second.generation != generation || !found->second.native) {
            return;
          }
          native = found->second.native;
        }
        auto* info = OH_ArkUI_CreateAccessibilityElementInfo();
        auto* event = OH_ArkUI_CreateAccessibilityEventInfo();
        if (info && event && FillFields(root_id, focused_id, node, info)) {
          OH_ArkUI_AccessibilityEventSetEventType(event, type);
          OH_ArkUI_AccessibilityEventSetElementInfo(event, info);
          OH_ArkUI_SendAccessibilityAsyncEvent(native, event, [](int32_t) {});
        }
        if (event) {
          OH_ArkUI_DestoryAccessibilityEventInfo(event);
        }
        if (info) {
          OH_ArkUI_DestoryAccessibilityElementInfo(info);
        }
      },
      component_id, generation, root_id, focused_id, std::move(node), type));
}

void QueueEvent(const std::string& component_id,
                const Provider& provider,
                int64_t id,
                ArkUI_AccessibilityEventType type,
                std::vector<base::OnceClosure>* out) {
  if (id < 0) {
    return;
  }
  const Node* node = GetNode(provider, id);
  if (!node) {
    return;
  }
  QueueEventForNode(component_id, provider.generation, provider.snapshot.root,
                    provider.focused, *node, type, out);
}

void AddDescendants(const Provider& provider,
                    const Node& node,
                    std::vector<int64_t>& ids,
                    std::unordered_set<int64_t>& seen,
                    bool recursive) {
  std::vector<int64_t> pending;
  pending.reserve(node.children.size());
  for (size_t i = node.children.size(); i > 0; --i) {
    pending.push_back(node.children[i - 1]);
  }
  while (!pending.empty()) {
    const int64_t child = pending.back();
    pending.pop_back();
    if (seen.insert(child).second) {
      ids.push_back(child);
      if (recursive) {
        if (const Node* descendant = GetNode(provider, child)) {
          for (size_t i = descendant->children.size(); i > 0; --i) {
            pending.push_back(descendant->children[i - 1]);
          }
        }
      }
    }
  }
}

int32_t FindById(const char* instance, int64_t id,
                 ArkUI_AccessibilitySearchMode mode, int32_t,
                 ArkUI_AccessibilityElementInfoList* list) {
  std::string queried_component;
  int32_t result = kFailure;
  {
    std::lock_guard lock(Mutex());
    Provider* provider = Find(instance, &queried_component);
    const Node* node = provider ? GetNode(*provider, id) : nullptr;
    if (node && list) {
      std::vector<int64_t> ids = {node->id};
      std::unordered_set<int64_t> seen = {node->id};
      // Logged as numbers only, never names or values. The first few queries
      // of each provider, then one in a hundred.
      const bool log = ++provider->queries <= 5 || provider->queries % 100 == 0;
      if (mode & ARKUI_ACCESSIBILITY_NATIVE_SEARCH_MODE_PREFETCH_PREDECESSORS) {
        const Node* parent =
            node->parent < 0 ? nullptr : GetNode(*provider, node->parent);
        while (parent && parent->id != node->id &&
               seen.insert(parent->id).second) {
          ids.push_back(parent->id);
          parent = parent->parent < 0 ? nullptr
                                      : GetNode(*provider, parent->parent);
        }
      }
      if (mode & ARKUI_ACCESSIBILITY_NATIVE_SEARCH_MODE_PREFETCH_SIBLINGS) {
        if (node->parent >= 0) {
          if (const Node* parent = GetNode(*provider, node->parent)) {
            for (int64_t sibling : parent->children) {
              if (seen.insert(sibling).second) {
                ids.push_back(sibling);
              }
            }
          }
        }
      }
      if (mode & (ARKUI_ACCESSIBILITY_NATIVE_SEARCH_MODE_PREFETCH_CHILDREN |
                  ARKUI_ACCESSIBILITY_NATIVE_SEARCH_MODE_PREFETCH_RECURSIVE_CHILDREN)) {
        AddDescendants(
            *provider, *node, ids, seen,
            mode &
                ARKUI_ACCESSIBILITY_NATIVE_SEARCH_MODE_PREFETCH_RECURSIVE_CHILDREN);
      }
      result = kSuccess;
      for (int64_t selected : ids) {
        if (const Node* found = GetNode(*provider, selected)) {
          if (!Fill(*provider, *found,
                    OH_ArkUI_AddAndGetAccessibilityElementInfo(list))) {
            result = kFailure;
            break;
          }
        }
      }
      if (log) {
        LOG(WARNING) << "OHOS accessibility: query #" << provider->queries
                     << " id=" << id << " mode=" << static_cast<int>(mode)
                     << " answered=" << ids.size()
                     << " snapshot_nodes=" << provider->snapshot.nodes.size();
      }
    }
  }
  NotifyProviderQueried(queried_component);
  return result;
}

int32_t FindByText(const char* instance, int64_t id, const char* text,
                   int32_t, ArkUI_AccessibilityElementInfoList* list) {
  std::string queried_component;
  int32_t result_code = kFailure;
  {
    std::lock_guard lock(Mutex());
    Provider* provider = Find(instance, &queried_component);
    const Node* node = provider ? GetNode(*provider, id) : nullptr;
    if (node && text && list) {
      std::vector<int64_t> ids = {node->id};
      std::unordered_set<int64_t> seen = {node->id};
      AddDescendants(*provider, *node, ids, seen, true);
      result_code = kSuccess;
      for (int64_t selected : ids) {
        const Node* result = GetNode(*provider, selected);
        if (result && (result->name.find(text) != std::string::npos ||
                       (!result->password &&
                        result->value.find(text) != std::string::npos))) {
          if (!Fill(*provider, *result,
                    OH_ArkUI_AddAndGetAccessibilityElementInfo(list))) {
            result_code = kFailure;
            break;
          }
        }
      }
    }
  }
  NotifyProviderQueried(queried_component);
  return result_code;
}

int32_t FindFocused(const char* instance, int64_t id,
                    ArkUI_AccessibilityFocusType type, int32_t,
                    ArkUI_AccessibilityElementInfo* info) {
  std::string queried_component;
  int32_t result = kFailure;
  {
    std::lock_guard lock(Mutex());
    Provider* provider = Find(instance, &queried_component);
    const Node* root = provider ? GetNode(*provider, id) : nullptr;
    if (root) {
      std::vector<int64_t> ids = {root->id};
      std::unordered_set<int64_t> seen = {root->id};
      AddDescendants(*provider, *root, ids, seen, true);
      for (int64_t selected : ids) {
        const Node* node = GetNode(*provider, selected);
        if (node &&
            ((type == ARKUI_ACCESSIBILITY_NATIVE_FOCUS_TYPE_ACCESSIBILITY &&
              node->id == provider->focused) ||
             (type == ARKUI_ACCESSIBILITY_NATIVE_FOCUS_TYPE_INPUT &&
              node->focused))) {
          result = Fill(*provider, *node, info) ? kSuccess : kFailure;
          break;
        }
      }
    }
  }
  NotifyProviderQueried(queried_component);
  return result;
}

int32_t FindNext(const char* instance, int64_t id,
                 ArkUI_AccessibilityFocusMoveDirection direction, int32_t,
                 ArkUI_AccessibilityElementInfo* info) {
  std::string queried_component;
  int32_t result = kFailure;
  {
    std::lock_guard lock(Mutex());
    Provider* provider = Find(instance, &queried_component);
    const Node* node = provider ? GetNode(*provider, id) : nullptr;
    if (node &&
        (direction == ARKUI_ACCESSIBILITY_NATIVE_DIRECTION_FORWARD ||
         direction == ARKUI_ACCESSIBILITY_NATIVE_DIRECTION_BACKWARD)) {
      const auto& order = provider->snapshot.order;
      auto found = std::find(order.begin(), order.end(), node->id);
      if (found != order.end()) {
        int index = static_cast<int>(found - order.begin());
        const int step =
            direction == ARKUI_ACCESSIBILITY_NATIVE_DIRECTION_FORWARD ? 1 : -1;
        for (index += step; index >= 0 && index < static_cast<int>(order.size());
             index += step) {
          const Node* next = GetNode(*provider, order[index]);
          if (next && next->visible &&
              IsFocusableStop(provider->snapshot.root, *next)) {
            result = Fill(*provider, *next, info) ? kSuccess : kFailure;
            break;
          }
        }
      }
    }
  }
  NotifyProviderQueried(queried_component);
  return result;
}

int32_t Execute(const char* instance, int64_t id,
                ArkUI_Accessibility_ActionType type,
                ArkUI_AccessibilityActionArguments* arguments, int32_t) {
  ActionCallback callback;
  Action action = Action::kClick;
  int64_t previous_focus = -1;
  std::string text;
  std::vector<base::OnceClosure> pending_events;
  std::string queried_component;
  {
    std::lock_guard lock(Mutex());
    Provider* provider = Find(instance, &queried_component);
    std::string component_id;
    for (const auto& [comp, entry] : Providers()) {
      if (&entry == provider) {
        component_id = comp;
        break;
      }
    }
    const Node* node = provider ? GetNode(*provider, id) : nullptr;
    if (!node || !provider->action) {
      if (type == ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_CLEAR_ACCESSIBILITY_FOCUS &&
          provider && provider->focused >= 0) {
        const int64_t cleared = provider->focused;
        provider->focused = -1;
        if (const Node* focused_node = GetNode(*provider, cleared)) {
          QueueEventForNode(component_id, provider->generation,
                            provider->snapshot.root, -1, *focused_node,
                            ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
                            &pending_events);
        }
        FlushEvents(std::move(pending_events));
        NotifyProviderQueried(queried_component);
        return kSuccess;
      }
      NotifyProviderQueried(queried_component);
      return kFailure;
    }
    id = node->id;
    switch (type) {
      case ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_CLICK:
        if (!node->enabled || !node->clickable) return kFailure;
        action = Action::kClick;
        break;
      case ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SET_TEXT: {
        if (!node->enabled || !node->editable || !arguments) return kFailure;
        char* value = nullptr;
        if (OH_ArkUI_FindAccessibilityActionArgumentByKey(
                arguments, "ACTION_ARGU_SET_TEXT", &value) != kSuccess ||
            !value) {
          return kFailure;
        }
        text = value;
        action = Action::kSetText;
        break;
      }
      case ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_GAIN_ACCESSIBILITY_FOCUS:
        action = Action::kFocus;
        if (provider->focused != id) {
          previous_focus = provider->focused;
          if (previous_focus >= 0) {
            QueueEvent(
                component_id, *provider, previous_focus,
                ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
                &pending_events);
          }
          provider->focused = id;
          QueueEvent(component_id, *provider, id,
                     ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUSED,
                     &pending_events);
        }
        break;
      case ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_CLEAR_ACCESSIBILITY_FOCUS:
        action = Action::kClearFocus;
        if (provider->focused != id) return kFailure;
        provider->focused = -1;
        QueueEvent(
            component_id, *provider, id,
            ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
            &pending_events);
        break;
      case ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SCROLL_FORWARD:
      case ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SCROLL_BACKWARD:
        if (!node->scrollable) return kFailure;
        action = type == ARKUI_ACCESSIBILITY_NATIVE_ACTION_TYPE_SCROLL_FORWARD
                     ? Action::kScrollForward
                     : Action::kScrollBackward;
        break;
      default:
        return kFailure;
    }
    callback = provider->action;
  }
  FlushEvents(std::move(pending_events));
  NotifyProviderQueried(queried_component);
  if (previous_focus >= 0) {
    callback.Run(previous_focus, Action::kClearFocus, std::string());
  }
  callback.Run(id, action, text);
  return kSuccess;
}

int32_t ClearFocus(const char* instance) {
  int64_t id = -1;
  ActionCallback callback;
  std::vector<base::OnceClosure> pending_events;
  std::string queried_component;
  {
    std::lock_guard lock(Mutex());
    Provider* provider = Find(instance, &queried_component);
    if (!provider) {
      return kFailure;
    }
    id = provider->focused;
    if (id < 0) {
      NotifyProviderQueried(queried_component);
      return kSuccess;
    }
    std::string component_id;
    for (const auto& [comp, entry] : Providers()) {
      if (&entry == provider) {
        component_id = comp;
        break;
      }
    }
    provider->focused = -1;
    if (const Node* focused_node = GetNode(*provider, id)) {
      QueueEventForNode(
          component_id, provider->generation, provider->snapshot.root, -1,
          *focused_node,
          ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
          &pending_events);
    } else {
      Node fallback;
      fallback.id = id;
      fallback.parent = provider->snapshot.root;
      fallback.role = "Column";
      QueueEventForNode(
          component_id, provider->generation, provider->snapshot.root, -1,
          std::move(fallback),
          ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
          &pending_events);
    }
    callback = provider->action;
  }
  FlushEvents(std::move(pending_events));
  NotifyProviderQueried(queried_component);
  if (callback) {
    callback.Run(id, Action::kClearFocus, std::string());
  }
  return kSuccess;
}

int32_t GetCursor(const char* instance, int64_t id, int32_t, int32_t* index) {
  std::lock_guard lock(Mutex());
  Provider* provider = Find(instance);
  const Node* node = provider ? GetNode(*provider, id) : nullptr;
  if (!node || !index || !node->editable || node->cursor < 0) return kFailure;
  *index = node->cursor;
  return kSuccess;
}

ArkUI_AccessibilityProviderCallbacksWithInstance callbacks = {
    FindById, FindByText, FindFocused, FindNext, Execute, ClearFocus, GetCursor};

}

void SetArkUiEventPoster(ArkUiEventPoster poster) {
  std::lock_guard lock(CallbackMutex());
  EventPosterStorage() = std::move(poster);
}

void SetProviderQueriedCallback(ProviderQueriedCallback callback) {
  std::lock_guard lock(CallbackMutex());
  QueriedCallbackStorage() = std::move(callback);
}

bool RegisterProvider(const std::string& component_id,
                      OH_NativeXComponent* component, void* window) {
  ArkUI_AccessibilityProvider* native = nullptr;
  if (OH_NativeXComponent_GetNativeAccessibilityProvider(component, &native) != 0 ||
      !native) {
    LOG(WARNING) << "OHOS accessibility: no provider for " << component_id;
    return false;
  }
  std::string instance;
  {
    std::lock_guard lock(Mutex());
    auto existing = Providers().find(component_id);
    if (existing != Providers().end() && existing->second.native == native &&
        existing->second.window == window) {
      return true;
    }
    static uint64_t next_generation = 0;
    Provider provider;
    provider.native = native;
    provider.window = window;
    provider.generation = ++next_generation;
    instance = component_id + ":" + std::to_string(provider.generation);
    provider.instance = instance;
    Node root;
    root.id = kRootId;
    root.parent = kRootParentId;
    root.role = "Web";
    provider.snapshot.nodes.emplace(kRootId, std::move(root));
    provider.snapshot.order.push_back(kRootId);
    Providers().insert_or_assign(component_id, std::move(provider));
  }
  const int32_t result = OH_ArkUI_AccessibilityProviderRegisterCallbackWithInstance(
      instance.c_str(), native, &callbacks);
  LOG(WARNING) << "OHOS accessibility: provider " << instance
               << " registered, result=" << result;
  if (result != kSuccess) {
    UnregisterProvider(component_id, window);
    return false;
  }
  return true;
}

void UnregisterProvider(const std::string& component_id, void* window) {
  std::lock_guard lock(Mutex());
  auto found = Providers().find(component_id);
  if (found != Providers().end() &&
      (!window || found->second.window == window)) {
    Providers().erase(found);
  }
}

uint64_t RequestedProviderGeneration(const std::string& component_id) {
  std::lock_guard lock(Mutex());
  auto found = Providers().find(component_id);
  return found != Providers().end() && found->second.requested
             ? found->second.generation : 0;
}

void PublishSnapshot(const std::string& component_id, uint64_t generation,
                     Snapshot snapshot,
                     ActionCallback action) {
  std::vector<base::OnceClosure> pending_events;
  {
    std::lock_guard lock(Mutex());
    auto found = Providers().find(component_id);
    if (found == Providers().end() || !found->second.requested ||
        found->second.generation != generation) {
      return;
    }
    Provider& provider = found->second;
    provider.action = std::move(action);
    if (provider.snapshot == snapshot) {
      return;
    }
    if (provider.snapshot.nodes.size() != snapshot.nodes.size()) {
      LOG(WARNING) << "OHOS accessibility: " << component_id << " snapshot "
                   << provider.snapshot.nodes.size() << " -> "
                   << snapshot.nodes.size() << " nodes";
    }
    if (provider.focused >= 0 && !snapshot.nodes.contains(provider.focused)) {
      QueueEvent(
          component_id, provider, provider.focused,
          ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
          &pending_events);
      provider.focused = -1;
    }
    provider.snapshot = std::move(snapshot);
    QueueEvent(component_id, provider, provider.snapshot.root,
               ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_PAGE_CONTENT_UPDATE,
               &pending_events);
  }
  FlushEvents(std::move(pending_events));
}

void ClearSnapshot(const std::string& component_id, uint64_t generation,
                   uint64_t owner) {
  std::vector<base::OnceClosure> pending_events;
  {
    std::lock_guard lock(Mutex());
    auto found = Providers().find(component_id);
    if (found == Providers().end() || found->second.generation != generation ||
        found->second.snapshot.owner != owner) {
      return;
    }
    Provider& provider = found->second;
    provider.action.Reset();
    if (provider.focused >= 0) {
      QueueEvent(
          component_id, provider, provider.focused,
          ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_ACCESSIBILITY_FOCUS_CLEARED,
          &pending_events);
      provider.focused = -1;
    }
    provider.snapshot = Snapshot();
    Node root;
    root.id = kRootId;
    root.parent = kRootParentId;
    root.role = "Web";
    provider.snapshot.nodes.emplace(kRootId, std::move(root));
    provider.snapshot.order.push_back(kRootId);
    QueueEvent(component_id, provider, kRootId,
               ARKUI_ACCESSIBILITY_NATIVE_EVENT_TYPE_PAGE_CONTENT_UPDATE,
               &pending_events);
  }
  FlushEvents(std::move(pending_events));
}

}
