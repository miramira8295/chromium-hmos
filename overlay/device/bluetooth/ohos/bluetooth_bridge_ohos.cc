// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "device/bluetooth/ohos/bluetooth_bridge_ohos.h"

#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"

namespace device {
namespace {

class BluetoothBridgeState {
 public:
  void SetCommandCallback(BluetoothCommandCallbackOhos callback) {
    base::AutoLock lock(lock_);
    command_callback_ = std::move(callback);
  }

  void SetEventCallback(BluetoothEventCallbackOhos callback) {
    scoped_refptr<base::SingleThreadTaskRunner> runner;
    if (callback && base::SingleThreadTaskRunner::HasCurrentDefault()) {
      runner = base::SingleThreadTaskRunner::GetCurrentDefault();
    }
    std::vector<BluetoothResponseCallbackOhos> abandoned;
    {
      base::AutoLock lock(lock_);
      if (!callback) {
        event_callback_.Reset();
        ui_task_runner_.reset();
        for (auto& [request_id, pending] : pending_responses_) {
          abandoned.push_back(std::move(pending));
        }
        pending_responses_.clear();
      } else {
        if (runner) {
          ui_task_runner_ = std::move(runner);
        }
        event_callback_ = std::move(callback);
      }
    }
    for (BluetoothResponseCallbackOhos& pending : abandoned) {
      base::DictValue response;
      response.Set("ok", false);
      response.Set("error", "HarmonyOS Bluetooth adapter torn down");
      std::move(pending).Run(std::move(response));
    }
  }

  void SendCommand(base::DictValue command,
                   BluetoothResponseCallbackOhos callback) {
    int request_id = 0;
    BluetoothCommandCallbackOhos dispatcher;
    scoped_refptr<base::SingleThreadTaskRunner> runner;
    {
      base::AutoLock lock(lock_);
      if (!ui_task_runner_ &&
          base::SingleThreadTaskRunner::HasCurrentDefault()) {
        ui_task_runner_ = base::SingleThreadTaskRunner::GetCurrentDefault();
      }
      runner = ui_task_runner_;
      dispatcher = command_callback_;
      request_id = ++next_request_id_;
      command.Set("id", request_id);
      pending_responses_.emplace(request_id, std::move(callback));
    }

    std::string command_json;
    if (!base::JSONWriter::Write(command, &command_json)) {
      PostFailRequest(request_id, "Could not encode Bluetooth command", runner);
      return;
    }

    if (!dispatcher || !dispatcher.Run(command_json)) {
      PostFailRequest(request_id, "HarmonyOS Bluetooth bridge is unavailable",
                      runner);
    }
  }

  void DispatchMessage(const std::string& message_json) {
    std::optional<base::Value> value =
        base::JSONReader::Read(message_json, base::JSON_PARSE_RFC);
    if (!value || !value->is_dict()) {
      return;
    }

    scoped_refptr<base::SingleThreadTaskRunner> runner;
    {
      base::AutoLock lock(lock_);
      runner = ui_task_runner_;
    }
    if (!runner) {
      return;
    }
    runner->PostTask(FROM_HERE,
                     base::BindOnce(&BluetoothBridgeState::DispatchMessageOnUi,
                                    base::Unretained(this),
                                    std::move(value->GetDict())));
  }

  void FailAllPending(const std::string& reason) {
    scoped_refptr<base::SingleThreadTaskRunner> runner;
    std::vector<int> ids;
    {
      base::AutoLock lock(lock_);
      runner = ui_task_runner_;
      ids.reserve(pending_responses_.size());
      for (const auto& [request_id, _] : pending_responses_) {
        ids.push_back(request_id);
      }
    }
    for (int request_id : ids) {
      PostFailRequest(request_id, reason, runner);
    }
  }

 private:
  void PostFailRequest(
      int request_id,
      const std::string& message,
      scoped_refptr<base::SingleThreadTaskRunner> preferred_runner) {
    scoped_refptr<base::SingleThreadTaskRunner> runner =
        std::move(preferred_runner);
    if (!runner && base::SingleThreadTaskRunner::HasCurrentDefault()) {
      runner = base::SingleThreadTaskRunner::GetCurrentDefault();
    }
    base::DictValue response;
    response.Set("id", request_id);
    response.Set("ok", false);
    response.Set("error", message);
    if (runner) {
      runner->PostTask(
          FROM_HERE,
          base::BindOnce(&BluetoothBridgeState::DispatchMessageOnUi,
                         base::Unretained(this), std::move(response)));
      return;
    }
    DispatchMessageOnUi(std::move(response));
  }

  void DispatchMessageOnUi(base::DictValue message) {
    if (const std::optional<int> request_id = message.FindInt("id");
        request_id && *request_id > 0) {
      BluetoothResponseCallbackOhos callback;
      {
        base::AutoLock lock(lock_);
        auto it = pending_responses_.find(*request_id);
        if (it == pending_responses_.end()) {
          return;
        }
        callback = std::move(it->second);
        pending_responses_.erase(it);
      }
      std::move(callback).Run(std::move(message));
      return;
    }

    BluetoothEventCallbackOhos event_cb;
    {
      base::AutoLock lock(lock_);
      event_cb = event_callback_;
    }
    if (event_cb) {
      event_cb.Run(message);
    }
  }

  base::Lock lock_;
  BluetoothCommandCallbackOhos command_callback_ GUARDED_BY(lock_);

  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner_ GUARDED_BY(lock_);
  BluetoothEventCallbackOhos event_callback_ GUARDED_BY(lock_);
  int next_request_id_ GUARDED_BY(lock_) = 0;
  std::map<int, BluetoothResponseCallbackOhos> pending_responses_
      GUARDED_BY(lock_);
};

BluetoothBridgeState& GetBridge() {
  static base::NoDestructor<BluetoothBridgeState> bridge;
  return *bridge;
}

}  // namespace

void SetBluetoothCommandCallbackOhos(BluetoothCommandCallbackOhos callback) {
  GetBridge().SetCommandCallback(std::move(callback));
}

void DispatchBluetoothMessageOhos(const std::string& message_json) {
  GetBridge().DispatchMessage(message_json);
}

void SetBluetoothEventCallbackOhos(BluetoothEventCallbackOhos callback) {
  GetBridge().SetEventCallback(std::move(callback));
}

void SendBluetoothCommandOhos(base::DictValue command,
                              BluetoothResponseCallbackOhos callback) {
  GetBridge().SendCommand(std::move(command), std::move(callback));
}

void FailAllPendingBluetoothRequestsOhos(const std::string& reason) {
  GetBridge().FailAllPending(reason);
}

}  // namespace device
