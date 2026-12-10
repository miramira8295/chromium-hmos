// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/device/wake_lock/power_save_blocker/power_save_blocker.h"

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

#include <window_manager/oh_window.h>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/thread_annotations.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"

namespace device {

namespace {

// Manages screen wake locks across all HarmonyOS application windows, including
// secondary windows (TabWindowAbility/PWA) and windows created/recreated after
// the wake lock was acquired. Locks are synchronized on a mutex only for state
// snapshots and applied outside any lock so window_manager IPC cannot block
// concurrent window registration.
class ScreenWakeLockCoordinator {
 public:
  static ScreenWakeLockCoordinator& GetInstance() {
    static base::NoDestructor<ScreenWakeLockCoordinator> instance;
    return *instance;
  }

  void Acquire() {
    std::vector<int32_t> windows_to_lock;
    {
      base::AutoLock lock(lock_);
      EnsureObserverRegisteredLocked();
      ++active_requests_;
      if (active_requests_ == 1u) {
        windows_to_lock = ui::GetOhosApplicationWindowIds();
      }
    }
    ApplyKeepScreenOn(windows_to_lock, true);
  }

  void Release() {
    std::vector<int32_t> windows_to_unlock;
    {
      base::AutoLock lock(lock_);
      if (active_requests_ == 0u) {
        LOG(ERROR) << "Cannot release unknown OHOS screen wake lock";
        return;
      }
      --active_requests_;
      if (active_requests_ == 0u) {
        windows_to_unlock.assign(locked_window_ids_.begin(),
                                 locked_window_ids_.end());
        locked_window_ids_.clear();
      }
    }
    for (int32_t window_id : windows_to_unlock) {
      const int32_t result =
          OH_WindowManager_SetWindowKeepScreenOn(window_id, false);
      if (result != 0) {
        LOG(ERROR) << "Failed to release OHOS screen wake lock for window "
                   << window_id << ": " << result;
      }
    }
  }

 private:
  friend class base::NoDestructor<ScreenWakeLockCoordinator>;
  ScreenWakeLockCoordinator() = default;

  void EnsureObserverRegisteredLocked() EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    if (observer_registered_) {
      return;
    }
    observer_registered_ = true;
    ui::SetOhosApplicationWindowIdChangedCallback(base::BindRepeating(
        &ScreenWakeLockCoordinator::OnWindowIdChanged, base::Unretained(this)));
  }

  void OnWindowIdChanged(int32_t window_id) {
    if (window_id <= 0) {
      return;
    }
    bool should_lock = false;
    {
      base::AutoLock lock(lock_);
      should_lock =
          active_requests_ > 0u && !locked_window_ids_.contains(window_id);
    }
    if (should_lock) {
      ApplyKeepScreenOn({window_id}, true);
    }
  }

  void ApplyKeepScreenOn(const std::vector<int32_t>& window_ids, bool on) {
    if (!on || window_ids.empty()) {
      return;
    }
    for (int32_t window_id : window_ids) {
      if (window_id <= 0) {
        continue;
      }
      const int32_t result =
          OH_WindowManager_SetWindowKeepScreenOn(window_id, true);
      if (result != 0) {
        LOG(ERROR) << "Failed to acquire OHOS screen wake lock for window "
                   << window_id << ": " << result;
        continue;
      }
      bool rollback = false;
      {
        base::AutoLock lock(lock_);
        if (active_requests_ > 0u) {
          locked_window_ids_.insert(window_id);
        } else {
          rollback = true;
        }
      }
      if (rollback) {
        OH_WindowManager_SetWindowKeepScreenOn(window_id, false);
      }
    }
  }

  base::Lock lock_;
  std::size_t active_requests_ GUARDED_BY(lock_) = 0u;
  std::set<int32_t> locked_window_ids_ GUARDED_BY(lock_);
  bool observer_registered_ GUARDED_BY(lock_) = false;
};

bool PreventsDisplaySleep(mojom::WakeLockType type) {
  switch (type) {
    case mojom::WakeLockType::kPreventAppSuspension:
      return false;
    case mojom::WakeLockType::kPreventDisplaySleep:
    case mojom::WakeLockType::kPreventDisplaySleepAllowDimming:
      return true;
  }
}

}  // namespace

class PowerSaveBlocker::Delegate {
 public:
  explicit Delegate(mojom::WakeLockType type) : active_(PreventsDisplaySleep(type)) {
    if (active_) {
      ScreenWakeLockCoordinator::GetInstance().Acquire();
    }
  }

  Delegate(const Delegate&) = delete;
  Delegate& operator=(const Delegate&) = delete;

  ~Delegate() {
    if (active_) {
      ScreenWakeLockCoordinator::GetInstance().Release();
    }
  }

 private:
  const bool active_;
};

PowerSaveBlocker::PowerSaveBlocker(
    mojom::WakeLockType type,
    mojom::WakeLockReason reason,
    const std::string& description,
    scoped_refptr<base::SequencedTaskRunner> ui_task_runner)
    : delegate_(ui_task_runner, type) {}

PowerSaveBlocker::~PowerSaveBlocker() = default;

}  // namespace device
