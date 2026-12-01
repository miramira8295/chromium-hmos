#!/usr/bin/env python3
"""Compile and exercise the engine's back-command guards on the host."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'overlay/chrome/browser/ui/ohos/aura_shell_runtime_bridge.cc').read_text()


def between(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


harness = r'''
#include <cassert>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace ukm {
using SourceId = long long;
constexpr SourceId kInvalidSourceId = 0;
}
namespace base {
std::string NumberToString(long long value) { return std::to_string(value); }
std::string StrCat(std::initializer_list<std::string> parts) {
  std::string text;
  for (const auto& part : parts) text += part;
  return text;
}
struct DictValue {
  using Value = std::variant<int, bool, std::string>;
  std::map<std::string, Value> values;
  const Value* Find(const char* key) const {
    auto it = values.find(key);
    return it == values.end() ? nullptr : &it->second;
  }
  const std::string* FindString(const char* key) const { return std::get_if<std::string>(Find(key)); }
  template<class T> std::optional<T> Get(const char* key) const {
    if (auto* value = std::get_if<T>(Find(key))) return *value;
    return {};
  }
  auto FindBool(const char* key) const { return Get<bool>(key); }
  auto FindInt(const char* key) const { return Get<int>(key); }
  void Set(const char* key, Value value) { values[key] = std::move(value); }
};
}
namespace content {
struct Entry {
  int id = 1;
  int GetUniqueID() const { return id; }
};
struct Frame {
  bool active = true, live = true;
  ukm::SourceId document = 20;
  bool IsActive() const { return active; }
  bool IsRenderFrameLive() const { return live; }
  auto GetPageUkmSourceId() { assert(active && live); return document; }
};
struct Controller {
  Entry* entry;
  Entry* GetLastCommittedEntry() { return entry; }
};
struct WebContents {
  Controller controller;
  Frame* frame;
  std::string tab, url;
  bool watcher = false;
  bool destroying = false;
  bool IsBeingDestroyed() const { return destroying; }
  Frame* GetPrimaryMainFrame() { return frame; }
  Controller& GetController() { return controller; }
  const std::string& GetVisibleURL() const { return url; }
  bool SignalCloseWatcherIfActive() { return std::exchange(watcher, false); }
};
}
std::string ShellTabId(content::WebContents* tab) { return tab->tab; }
std::string ShellVisibleUrl(const std::string& url) { return url; }
struct FullscreenController {
  bool fullscreen = false;
  bool IsTabFullscreen() const { return fullscreen; }
  void ExitFullscreenModeForTab(content::WebContents*) { fullscreen = false; }
};
struct Browser { FullscreenController controller; bool dialog = false; };
auto* GetFullscreenController(Browser* browser) { return &browser->controller; }
bool CloseTopBrowserDialog(Browser* browser) { return std::exchange(browser->dialog, false); }
base::DictValue last_event;
void DispatchRuntimeEvent(int, base::DictValue event) { last_event = std::move(event); }
'''
harness += between('std::string ShellBackNavigationId(', 'content::WebContents* FindTabById(')
harness += '''
bool ran_fallback;
void Execute(const std::string& action, content::WebContents* active, Browser* browser,
             const base::DictValue& command) {
  const auto* name = &action;
  const int widget = 1;
  ran_fallback = false;
  last_event = {};
'''
harness += between('  if ((*name == "handleBack"', '  if (!browser || !tabs)')
harness += '  if (action == "handleBack") {\n'
harness += between("    // The system's back gesture", '  } else if (*name == "insertText"')
harness += '''  } else {
    ran_fallback = true;
  }
}
'''
harness += '''
struct Tabs {
  content::WebContents* active;
  content::WebContents* GetActiveWebContents() { return active; }
};
bool closed;
void Close(Tabs* tabs, content::WebContents* target, const base::DictValue& command) {
  closed = false;
'''
close_code = source[source.index('void CloseTabById('):]
harness += close_code[close_code.index('  if (!target'):close_code.index('  const int index')]
harness += '  closed = true;\n}\n'
harness += r'''
int main() {
  content::Entry entry;
  content::Frame frame;
  content::WebContents tab{{&entry}, &frame, "7", "https://comic.test/"};
  Browser browser;
  const std::string saved = ShellBackNavigationId(&tab);
  assert(!saved.empty());
  base::DictValue target;
  target.Set("tabId", tab.tab);
  target.Set("url", tab.url);
  target.Set("navigationId", saved);
  target.Set("requestId", 17);
  auto stale = [&](content::WebContents* current) {
    browser.controller.fullscreen = true;
    for (auto action : {"handleBack", "back", "home", "closeTabById"}) {
      Execute(action, current, &browser, target);
      assert(!ran_fallback && browser.controller.fullscreen);
      if (std::string(action) == "handleBack") {
        assert(last_event.FindInt("requestId") == 17 && last_event.FindBool("handled") == true);
        assert(!last_event.Find("by"));
      }
    }
  };
  assert(MatchesShellBackTarget(&tab, target));
  stale(nullptr);
  tab.tab = "8"; stale(&tab); tab.tab = "7";
  tab.url += "next"; stale(&tab); tab.url = *target.FindString("url");
  ++entry.id; stale(&tab); --entry.id;
  ++frame.document; stale(&tab); --frame.document;
  tab.destroying = true; assert(ShellBackNavigationId(&tab).empty()); stale(&tab); tab.destroying = false;
  frame.live = false; assert(ShellBackNavigationId(&tab).empty()); stale(&tab); frame.live = true;
  frame.active = false; assert(ShellBackNavigationId(&tab).empty()); stale(&tab); frame.active = true;
  frame.document = ukm::kInvalidSourceId; assert(ShellBackNavigationId(&tab).empty()); frame.document = 20;
  tab.frame = nullptr; assert(ShellBackNavigationId(&tab).empty()); tab.frame = &frame;
  tab.controller.entry = nullptr; assert(ShellBackNavigationId(&tab).empty()); tab.controller.entry = &entry;
  for (auto field : {"tabId", "navigationId", "url"}) {
    auto malformed = target;
    malformed.Set(field, 0);
    assert(!MatchesShellBackTarget(&tab, malformed));
  }
  base::DictValue legacy;
  legacy.Set("url", "legacy payload");
  assert(MatchesShellBackTarget(&tab, legacy));
  legacy.Set("tabId", tab.tab);
  assert(!MatchesShellBackTarget(&tab, legacy));
  legacy.values.erase("url");
  assert(MatchesShellBackTarget(&tab, legacy));
  auto background = tab;
  Tabs tabs{&tab};
  Close(&tabs, &background, target); assert(!closed);
  Close(&tabs, &tab, target); assert(closed);
  Close(&tabs, &background, {}); assert(closed);
  for (auto action : {"back", "home", "closeTabById"}) {
    Execute(action, &tab, &browser, target);
    assert(ran_fallback);
  }
  target.Set("fullscreenOnly", true);
  browser.controller.fullscreen = true;
  browser.dialog = tab.watcher = true;
  Execute("handleBack", &tab, &browser, target);
  assert(*last_event.FindString("by") == "fullscreen" && !browser.controller.fullscreen);
  assert(browser.dialog && tab.watcher);
  Execute("handleBack", &tab, &browser, target);
  assert(last_event.FindBool("handled") == true && !last_event.Find("by"));
  assert(browser.dialog && tab.watcher);
  target.values.erase("fullscreenOnly");
  Execute("handleBack", &tab, &browser, target);
  assert(*last_event.FindString("by") == "browserDialog" && !browser.dialog && tab.watcher);
  Execute("handleBack", &tab, &browser, target);
  assert(*last_event.FindString("by") == "page" && !tab.watcher);
  Execute("handleBack", &tab, &browser, target);
  assert(last_event.FindBool("handled") == false);
}
'''

with tempfile.TemporaryDirectory(prefix='shell-back-') as folder:
    cpp, binary = Path(folder) / 'check.cc', Path(folder) / 'check'
    cpp.write_text(harness)
    subprocess.run(['clang++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    str(cpp), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: stale back targets, reload identity, legacy commands and fullscreen priority')
