#!/usr/bin/env python3
"""Exercise close receipts using Chromium's RemovedTab input on the host."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
bridge = (root / 'overlay/chrome/browser/ui/ohos/aura_shell_runtime_bridge.cc').read_text()
start = bridge.index('void NotifyRestorableTabClosures(')
end = bridge.index('sessions::TabRestoreService* RestoreServiceFor(', start)
assert 'NotifyRestorableTabClosures(widget_, tab_strip_model, change)' in bridge
legacy_close = bridge.split('} else if (*name == "closeTab") {', 1)[1].split(
    '} else if (*name == "moveTabToNewWindow")', 1)[0]
assert legacy_close.index('CloseTabById(widget, tabs, command);') < legacy_close.index(
    'return;') < legacy_close.index('ReadTabIndex(tabs, command)')
close_by_id = bridge.split('void CloseTabById(', 1)[1]
after_close = close_by_id.split('tabs->CloseWebContentsAt(', 1)[1].split(';', 1)[1].split('\n}', 1)[0]

stubs = r'''
#include <cassert>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gfx { using AcceleratedWidget = int; }
namespace base {
std::string NumberToString(int value) { return std::to_string(value); }
struct DictValue : std::map<std::string, std::string> {
  void Set(const char* key, const std::string& value) { (*this)[key] = value; }
  void Set(const char* key, const char* value) { (*this)[key] = value; }
  void Set(const char* key, bool value) { (*this)[key] = value ? "true" : "false"; }
};
}
struct Contents {
  std::string id;
  Contents* opener = nullptr;
  Contents* GetWeakPtr() { return this; }
};
std::string ShellTabId(Contents* contents) { return contents->id; }
namespace chrome::ohos {
Contents* PageOpenerOf(Contents* contents) { return contents->opener; }
}
std::map<int, Contents*> openers;
auto& OpenersByClosedEntry() { return openers; }
struct SessionID {
  int value;
  bool is_valid() const { return value > 0; }
  int id() const { return value; }
};
struct Profile {
  bool incognito = false;
  bool IsOffTheRecord() const { return incognito; }
};
struct TabStripModel {
  static constexpr int kNoTab = -1;
  Contents* first = nullptr;
  int activated = kNoTab;
  int GetIndexOfWebContents(Contents* item) { return item == first ? 0 : kNoTab; }
  void ActivateTabAt(int index) { assert(index == 0); activated = index; }
  Profile owner;
  Profile* profile() { return &owner; }
};
struct TabStripModelChange {
  enum Type { kRemoved, kMoved };
  struct RemovedTab { Contents* contents; std::optional<SessionID> session_id; };
  struct Remove { std::vector<RemovedTab> contents; };
  Type kind;
  Remove removal;
  Type type() const { return kind; }
  const Remove* GetRemove() const { return &removal; }
};
std::vector<std::pair<int, base::DictValue>> events;
void DispatchRuntimeEvent(int widget, base::DictValue event) {
  events.emplace_back(widget, std::move(event));
}
'''

cases = r'''
int main() {
  TabStripModel tabs;
  Contents parent{"7"}, a{"8", &parent}, b{"9"}, unaddressable{""};
  // An opener moved to another window must not activate the invalid index -1.
  activate_opener(&tabs, &parent);
  assert(tabs.activated == TabStripModel::kNoTab);
  tabs.first = &parent;
  activate_opener(&tabs, &parent);
  assert(tabs.activated == 0);
  // Allow B to close in a different window while A's beforeunload is open.
  TabStripModelChange first{TabStripModelChange::kRemoved, {{{&b, SessionID{82}}}}};
  NotifyRestorableTabClosures(2, &tabs, first);
  TabStripModelChange second{TabStripModelChange::kRemoved,
      {{{&a, SessionID{83}}, {&b, std::nullopt}, {&b, SessionID{-1}},
        {&unaddressable, SessionID{84}}}}};
  NotifyRestorableTabClosures(1, &tabs, second);
  assert(events.size() == 2);
  assert(events[0].first == 2 && events[0].second.at("tabId") == "9");
  assert(events[0].second.at("closedId") == "82");
  assert(events[1].first == 1 && events[1].second.at("tabId") == "8");
  assert(events[1].second.at("closedId") == "83");
  assert(events[1].second.at("event") == "tabClosed");
  assert(events[1].second.at("incognito") == "false");
  assert(openers.size() == 1 && openers.at(83) == &parent);

  tabs.owner.incognito = true;
  NotifyRestorableTabClosures(3, &tabs, second);
  tabs.owner.incognito = false;
  second.kind = TabStripModelChange::kMoved;
  NotifyRestorableTabClosures(1, &tabs, second);
  assert(events.size() == 2 && openers.size() == 1);
}
'''

with tempfile.TemporaryDirectory(prefix='tab-close-receipt-') as folder:
    cpp = Path(folder) / 'receipt.cc'
    binary = Path(folder) / 'receipt'
    cpp.write_text(stubs + bridge[start:end] +
                   'void activate_opener(TabStripModel* tabs, Contents* opener) {\n' +
                   after_close + '\n}\n' + cases)
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    str(cpp), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: per-window tab close receipts and opener identity')
