// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/device/serial/serial_device_enumerator_ohos.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <utility>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "components/device_event_log/device_event_log.h"
#include "services/device/usb/ohos/usb_bridge_ohos.h"

namespace device {

SerialDeviceEnumeratorOhos::SerialDeviceEnumeratorOhos() {
  SetSerialEventCallbackOhos(
      base::BindRepeating(&SerialDeviceEnumeratorOhos::OnPlatformEvent,
                          weak_factory_.GetWeakPtr()));
  RefreshPorts();
}

SerialDeviceEnumeratorOhos::~SerialDeviceEnumeratorOhos() {
  SetSerialEventCallbackOhos(UsbEventCallbackOhos());
}

void SerialDeviceEnumeratorOhos::GetDevicesWhenReady(
    GetDevicesCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (initialized_ && !refresh_in_flight_) {
    std::move(callback).Run(GetDevices());
    return;
  }
  pending_get_devices_.push_back(std::move(callback));
  if (!refresh_in_flight_) {
    RefreshPorts();
  }
}

void SerialDeviceEnumeratorOhos::RefreshPorts() {
  if (refresh_in_flight_) {
    refresh_again_ = true;
    return;
  }
  refresh_in_flight_ = true;
  base::DictValue command;
  command.Set("method", "serialEnumerate");
  SendUsbCommandOhos(
      std::move(command),
      base::BindOnce(&SerialDeviceEnumeratorOhos::OnRefreshComplete,
                     weak_factory_.GetWeakPtr()));
}

void SerialDeviceEnumeratorOhos::OnRefreshComplete(base::DictValue response) {
  refresh_in_flight_ = false;
  if (response.FindBool("ok").value_or(false)) {
    initialized_ = true;
    std::set<int> seen;
    if (const base::ListValue* ports = response.FindList("ports")) {
      for (const base::Value& value : *ports) {
        const base::DictValue* source = value.GetIfDict();
        if (!source) {
          continue;
        }
        const int port_id = source->FindInt("portId").value_or(-1);
        const std::string* device_name = source->FindString("deviceName");
        if (port_id < 0 || !device_name) {
          continue;
        }
        seen.insert(port_id);
        if (tokens_by_port_id_.contains(port_id)) {
          continue;
        }

        auto info = mojom::SerialPortInfo::New();
        info->token = base::UnguessableToken::Create();
        info->path = base::FilePath::FromASCII("/ohos/serial/" +
                                               base::NumberToString(port_id));
        info->type = mojom::SerialPortType::PLATFORM_SERIAL;
        const std::string* product_name = source->FindString("productName");
        info->display_name =
            (product_name && !product_name->empty()) ? *product_name
                                                     : *device_name;
        if (std::optional<int> vid = source->FindInt("vendorId");
            vid && *vid >= 0 && *vid <= 65535) {
          info->has_vendor_id = true;
          info->vendor_id = static_cast<uint16_t>(*vid);
        }
        if (std::optional<int> pid = source->FindInt("productId");
            pid && *pid >= 0 && *pid <= 65535) {
          info->has_product_id = true;
          info->product_id = static_cast<uint16_t>(*pid);
        }
        if (const std::string* serial_num = source->FindString("serialNumber");
            serial_num && !serial_num->empty()) {
          info->serial_number = *serial_num;
        }
        info->connected = true;
        tokens_by_port_id_.emplace(port_id, info->token);
        AddPort(std::move(info));
      }
    }

    for (auto it = tokens_by_port_id_.begin();
         it != tokens_by_port_id_.end();) {
      if (seen.contains(it->first)) {
        ++it;
        continue;
      }
      const base::UnguessableToken token = it->second;
      it = tokens_by_port_id_.erase(it);
      RemovePort(token);
    }
  } else {
    const std::string* error = response.FindString("error");
    SERIAL_LOG(ERROR) << "Serial enumeration failed: "
                      << (error ? *error : "unknown error");
  }

  std::vector<GetDevicesCallback> callbacks;
  callbacks.swap(pending_get_devices_);
  auto snapshot = GetDevices();
  for (auto& cb : callbacks) {
    std::vector<mojom::SerialPortInfoPtr> copy;
    copy.reserve(snapshot.size());
    for (const auto& entry : snapshot) {
      copy.push_back(entry.Clone());
    }
    std::move(cb).Run(std::move(copy));
  }

  if (refresh_again_) {
    refresh_again_ = false;
    RefreshPorts();
  }
}

void SerialDeviceEnumeratorOhos::OnPlatformEvent(const base::DictValue& event) {
  const std::string* type = event.FindString("event");
  if (type && *type == "devicesChanged") {
    RefreshPorts();
  }
}

}  // namespace device
