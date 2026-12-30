// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "net/base/network_change_notifier_ohos.h"

#include <network/netmanager/net_connection.h>
#include <network/netmanager/net_connection_type.h>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <memory>
#include <string>

#include "base/containers/span.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "net/dns/system_dns_config_change_notifier.h"

namespace net {

namespace {

template <size_t N>
std::string ReadNativeString(const char (&value)[N]) {
  return std::string(std::begin(value),
                     std::find(std::begin(value), std::end(value), '\0'));
}

struct NetSnapshot {
  bool valid = false;
  int32_t net_id = 0;
  bool has_caps = false;
  NetworkChangeNotifier::ConnectionType connection_type =
      NetworkChangeNotifier::CONNECTION_NONE;
  NetworkChangeNotifier::ConnectionCost connection_cost =
      NetworkChangeNotifier::CONNECTION_COST_UNKNOWN;
  bool has_props = false;
  std::string ip_signature;
  std::string dns_signature;
};

struct OhosNetState {
  base::Lock lock;
  bool active GUARDED_BY(lock) = false;
  NetworkChangeNotifier::ConnectionType connection_type GUARDED_BY(lock) =
      NetworkChangeNotifier::CONNECTION_UNKNOWN;
  NetworkChangeNotifier::ConnectionCost connection_cost GUARDED_BY(lock) =
      NetworkChangeNotifier::CONNECTION_COST_UNKNOWN;
  int32_t default_net_id GUARDED_BY(lock) = 0;
  std::string ip_signature GUARDED_BY(lock);
  std::string dns_signature GUARDED_BY(lock);
  uint32_t callback_id GUARDED_BY(lock) = 0;
  bool callback_registered GUARDED_BY(lock) = false;
};

OhosNetState& GetState() {
  static base::NoDestructor<OhosNetState> state;
  return *state;
}

std::atomic<bool> g_callback_registered{false};

NetworkChangeNotifier::ConnectionType MapCapabilitiesToConnectionType(
    const NetConn_NetCapabilities& caps) {
  const size_t count = static_cast<size_t>(
      std::clamp(caps.bearerTypesSize, 0, NETCONN_MAX_BEARER_TYPE_SIZE));
  bool has_wifi = false;
  bool has_cellular = false;
  bool has_bluetooth = false;
  bool has_vpn = false;
  for (NetConn_NetBearerType bearer : base::span(caps.bearerTypes).first(count)) {
    switch (bearer) {
      case NETCONN_BEARER_ETHERNET:
        return NetworkChangeNotifier::CONNECTION_ETHERNET;
      case NETCONN_BEARER_WIFI:
        has_wifi = true;
        break;
      case NETCONN_BEARER_CELLULAR:
        has_cellular = true;
        break;
      case NETCONN_BEARER_BLUETOOTH:
        has_bluetooth = true;
        break;
      case NETCONN_BEARER_VPN:
        has_vpn = true;
        break;
      default:
        break;
    }
  }
  if (has_wifi) {
    return NetworkChangeNotifier::CONNECTION_WIFI;
  }
  if (has_cellular) {
    return NetworkChangeNotifier::CONNECTION_4G;
  }
  if (has_bluetooth) {
    return NetworkChangeNotifier::CONNECTION_BLUETOOTH;
  }
  if (has_vpn) {
    return NetworkChangeNotifier::CONNECTION_UNKNOWN;
  }
  return NetworkChangeNotifier::CONNECTION_UNKNOWN;
}

NetworkChangeNotifier::ConnectionCost MapCapabilitiesToConnectionCost(
    const NetConn_NetCapabilities& caps) {
  const size_t count = static_cast<size_t>(
      std::clamp(caps.netCapsSize, 0, NETCONN_MAX_CAP_SIZE));
  for (NetConn_NetCap cap : base::span(caps.netCaps).first(count)) {
    if (cap == NETCONN_NET_CAPABILITY_NOT_METERED) {
      return NetworkChangeNotifier::CONNECTION_COST_UNMETERED;
    }
  }
  int32_t is_metered = 0;
  if (OH_NetConn_IsDefaultNetMetered(&is_metered) == 0) {
    return is_metered ? NetworkChangeNotifier::CONNECTION_COST_METERED
                      : NetworkChangeNotifier::CONNECTION_COST_UNMETERED;
  }
  return NetworkChangeNotifier::CONNECTION_COST_UNKNOWN;
}

std::string BuildIpSignature(const NetConn_ConnectionProperties& props) {
  std::string sig = ReadNativeString(props.ifaceName);
  sig.push_back('|');
  const size_t count = static_cast<size_t>(
      std::clamp(props.netAddrListSize, 0, NETCONN_MAX_ADDR_SIZE));
  for (const auto& addr : base::span(props.netAddrList).first(count)) {
    sig.append(base::NumberToString(static_cast<unsigned>(addr.family)));
    sig.push_back(':');
    sig.append(ReadNativeString(addr.address));
    sig.push_back('/');
    sig.append(base::NumberToString(static_cast<unsigned>(addr.prefixlen)));
    sig.push_back(';');
  }
  return sig;
}

std::string BuildDnsSignature(const NetConn_ConnectionProperties& props) {
  std::string sig = ReadNativeString(props.domain);
  sig.push_back('|');
  const size_t count = static_cast<size_t>(
      std::clamp(props.dnsListSize, 0, NETCONN_MAX_ADDR_SIZE));
  for (const auto& addr : base::span(props.dnsList).first(count)) {
    sig.append(base::NumberToString(static_cast<unsigned>(addr.family)));
    sig.push_back(':');
    sig.append(ReadNativeString(addr.address));
    sig.push_back(';');
  }
  return sig;
}

NetSnapshot QueryNetSnapshot(NetConn_NetHandle* handle,
                             const NetConn_NetCapabilities* known_caps,
                             const NetConn_ConnectionProperties* known_props) {
  NetSnapshot snap;
  if (!handle || handle->netId == 0) {
    return snap;
  }
  snap.valid = true;
  snap.net_id = handle->netId;

  if (known_caps) {
    snap.has_caps = true;
    snap.connection_type = MapCapabilitiesToConnectionType(*known_caps);
    snap.connection_cost = MapCapabilitiesToConnectionCost(*known_caps);
  } else {
    NetConn_NetCapabilities caps = {};
    if (OH_NetConn_GetNetCapabilities(handle, &caps) == 0) {
      snap.has_caps = true;
      snap.connection_type = MapCapabilitiesToConnectionType(caps);
      snap.connection_cost = MapCapabilitiesToConnectionCost(caps);
    }
  }

  if (known_props) {
    snap.has_props = true;
    snap.ip_signature = BuildIpSignature(*known_props);
    snap.dns_signature = BuildDnsSignature(*known_props);
  } else {
    // NetConn_ConnectionProperties is ~110 KB; always allocate on the heap.
    auto props = std::make_unique<NetConn_ConnectionProperties>();
    if (OH_NetConn_GetConnectionProperties(handle, props.get()) == 0) {
      snap.has_props = true;
      snap.ip_signature = BuildIpSignature(*props);
      snap.dns_signature = BuildDnsSignature(*props);
    }
  }
  return snap;
}

NetSnapshot QueryDefaultNetSnapshot() {
  NetConn_NetHandle handle = {};
  if (OH_NetConn_GetDefaultNet(&handle) != 0 || handle.netId == 0) {
    return NetSnapshot();
  }
  return QueryNetSnapshot(&handle, /*known_caps=*/nullptr,
                          /*known_props=*/nullptr);
}

void ApplySnapshotAndNotify(const NetSnapshot& snap, bool force_ip_change) {
  bool notify_type = false;
  bool notify_cost = false;
  bool notify_ip = false;
  bool refresh_dns = false;

  {
    OhosNetState& state = GetState();
    base::AutoLock lock(state.lock);
    if (!state.active) {
      return;
    }

    if (!snap.valid) {
      if (state.connection_type != NetworkChangeNotifier::CONNECTION_NONE) {
        state.connection_type = NetworkChangeNotifier::CONNECTION_NONE;
        notify_type = true;
      }
      if (state.connection_cost !=
          NetworkChangeNotifier::CONNECTION_COST_UNKNOWN) {
        state.connection_cost = NetworkChangeNotifier::CONNECTION_COST_UNKNOWN;
        notify_cost = true;
      }
      if (state.default_net_id != 0 || !state.ip_signature.empty()) {
        notify_ip = true;
      }
      if (!state.dns_signature.empty()) {
        refresh_dns = true;
      }
      state.default_net_id = 0;
      state.ip_signature.clear();
      state.dns_signature.clear();
    } else {
      const bool net_changed = (state.default_net_id != snap.net_id);
      if (net_changed) {
        state.default_net_id = snap.net_id;
        notify_ip = true;
      }

      if (snap.has_caps) {
        if (state.connection_type != snap.connection_type) {
          state.connection_type = snap.connection_type;
          notify_type = true;
        }
        if (state.connection_cost != snap.connection_cost) {
          state.connection_cost = snap.connection_cost;
          notify_cost = true;
        }
      } else if (state.connection_type ==
                 NetworkChangeNotifier::CONNECTION_NONE) {
        state.connection_type = NetworkChangeNotifier::CONNECTION_UNKNOWN;
        notify_type = true;
      }

      if (snap.has_props) {
        if (state.ip_signature != snap.ip_signature) {
          state.ip_signature = snap.ip_signature;
          notify_ip = true;
        }
        if (state.dns_signature != snap.dns_signature) {
          state.dns_signature = snap.dns_signature;
          refresh_dns = true;
        }
      }

      if (force_ip_change) {
        notify_ip = true;
      }
    }
  }

  // Dispatch outside OhosNetState::lock to avoid lock-order inversion.
  NetworkChangeNotifierOhos::NotifyChanges(notify_type, notify_cost, notify_ip,
                                           refresh_dns);
}

void OnNetworkAvailable(NetConn_NetHandle* net_handle) {
  if (!net_handle || net_handle->netId == 0) {
    return;
  }
  NetSnapshot snap = QueryNetSnapshot(net_handle, /*known_caps=*/nullptr,
                                      /*known_props=*/nullptr);
  ApplySnapshotAndNotify(snap, /*force_ip_change=*/true);
}

void OnNetCapabilitiesChange(NetConn_NetHandle* net_handle,
                             NetConn_NetCapabilities* net_capabilities) {
  if (!net_handle || net_handle->netId == 0 || !net_capabilities) {
    return;
  }
  NetSnapshot snap = QueryNetSnapshot(net_handle, net_capabilities,
                                      /*known_props=*/nullptr);
  ApplySnapshotAndNotify(snap, /*force_ip_change=*/false);
}

void OnConnectionPropertiesChange(
    NetConn_NetHandle* net_handle,
    NetConn_ConnectionProperties* conn_properties) {
  if (!net_handle || net_handle->netId == 0 || !conn_properties) {
    return;
  }
  NetSnapshot snap = QueryNetSnapshot(net_handle, /*known_caps=*/nullptr,
                                      conn_properties);
  ApplySnapshotAndNotify(snap, /*force_ip_change=*/false);
}

void OnNetLost(NetConn_NetHandle* net_handle) {
  // During Wi-Fi <-> cellular handoff, another default network may already be
  // active. Re-query outside the lock before declaring offline.
  NetConn_NetHandle current = {};
  if (OH_NetConn_GetDefaultNet(&current) == 0 && current.netId != 0 &&
      (!net_handle || current.netId != net_handle->netId)) {
    NetSnapshot snap = QueryNetSnapshot(&current, /*known_caps=*/nullptr,
                                        /*known_props=*/nullptr);
    ApplySnapshotAndNotify(snap, /*force_ip_change=*/true);
    return;
  }
  ApplySnapshotAndNotify(NetSnapshot(), /*force_ip_change=*/false);
}

void OnNetUnavailable(void) {
  ApplySnapshotAndNotify(NetSnapshot(), /*force_ip_change=*/false);
}

}  // namespace

NetworkChangeNotifierOhos::NetworkChangeNotifierOhos()
    : NetworkChangeNotifier(NetworkChangeCalculatorParamsOhos()) {
  const NetSnapshot initial = QueryDefaultNetSnapshot();
  const ConnectionType init_type =
      initial.valid ? (initial.has_caps ? initial.connection_type
                                        : CONNECTION_UNKNOWN)
                    : CONNECTION_NONE;
  const ConnectionCost init_cost =
      initial.valid ? initial.connection_cost : CONNECTION_COST_UNKNOWN;
  const int32_t init_net_id = initial.valid ? initial.net_id : 0;

  {
    OhosNetState& state = GetState();
    base::AutoLock lock(state.lock);
    state.active = true;
    state.connection_type = init_type;
    state.connection_cost = init_cost;
    state.default_net_id = init_net_id;
    state.ip_signature = initial.ip_signature;
    state.dns_signature = initial.dns_signature;
  }

  NetConn_NetConnCallback callback = {};
  callback.onNetworkAvailable = &OnNetworkAvailable;
  callback.onNetCapabilitiesChange = &OnNetCapabilitiesChange;
  // Exact field spelling in HarmonyOS NDK net_connection_type.h.
  callback.onConnetionProperties = &OnConnectionPropertiesChange;
  callback.onNetLost = &OnNetLost;
  callback.onNetUnavailable = &OnNetUnavailable;
  callback.onNetBlockStatusChange = nullptr;

  uint32_t cb_id = 0;
  const int32_t cb_rc = OH_NetConn_RegisterDefaultNetConnCallback(&callback,
                                                                  &cb_id);
  if (cb_rc == 0) {
    bool should_unregister = false;
    {
      OhosNetState& state = GetState();
      base::AutoLock lock(state.lock);
      if (state.active) {
        state.callback_id = cb_id;
        state.callback_registered = true;
        g_callback_registered.store(true, std::memory_order_release);
      } else {
        should_unregister = true;
      }
    }
    if (should_unregister) {
      OH_NetConn_UnregisterNetConnCallback(cb_id);
    }
  } else {
    g_callback_registered.store(false, std::memory_order_release);
  }

  LOG(INFO) << "OHOS NetworkChangeNotifier: init type="
            << ConnectionTypeToString(init_type) << " net_id=" << init_net_id
            << " callback_rc=" << cb_rc;
}

NetworkChangeNotifierOhos::~NetworkChangeNotifierOhos() {
  ClearGlobalPointer();

  uint32_t cb_id = 0;
  bool was_registered = false;
  {
    OhosNetState& state = GetState();
    base::AutoLock lock(state.lock);
    state.active = false;
    cb_id = state.callback_id;
    was_registered = state.callback_registered;
    state.callback_registered = false;
    state.callback_id = 0;
    g_callback_registered.store(false, std::memory_order_release);
  }

  // Unregister outside the lock to avoid deadlock with Binder callback threads.
  if (was_registered) {
    OH_NetConn_UnregisterNetConnCallback(cb_id);
  }
}

// static
NetworkChangeNotifier::NetworkChangeCalculatorParams
NetworkChangeNotifierOhos::NetworkChangeCalculatorParamsOhos() {
  NetworkChangeCalculatorParams params;
  params.ip_address_offline_delay_ = base::Milliseconds(2000);
  params.ip_address_online_delay_ = base::Milliseconds(1000);
  params.connection_type_offline_delay_ = base::Milliseconds(500);
  params.connection_type_online_delay_ = base::Milliseconds(500);
  return params;
}

// static
bool NetworkChangeNotifierOhos::IsCallbackRegistered() {
  return g_callback_registered.load(std::memory_order_acquire);
}

// static
void NetworkChangeNotifierOhos::NotifyChanges(bool notify_type,
                                              bool notify_cost,
                                              bool notify_ip,
                                              bool refresh_dns) {
  if (notify_type) {
    NetworkChangeNotifier::NotifyObserversOfConnectionTypeChange();
  }
  if (notify_cost) {
    NetworkChangeNotifier::NotifyObserversOfConnectionCostChange();
  }
  if (notify_ip) {
    NetworkChangeNotifier::NotifyObserversOfIPAddressChange();
  } else if (refresh_dns) {
    if (auto* dns_notifier =
            NetworkChangeNotifier::GetSystemDnsConfigNotifier()) {
      dns_notifier->RefreshConfig();
    }
  }
}

NetworkChangeNotifier::ConnectionType
NetworkChangeNotifierOhos::GetCurrentConnectionType() const {
  OhosNetState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.connection_type;
}

NetworkChangeNotifier::ConnectionCost
NetworkChangeNotifierOhos::GetCurrentConnectionCost() {
  OhosNetState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.connection_cost;
}

}  // namespace net
