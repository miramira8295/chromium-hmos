// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef NET_BASE_NETWORK_CHANGE_NOTIFIER_OHOS_H_
#define NET_BASE_NETWORK_CHANGE_NOTIFIER_OHOS_H_

#include "net/base/net_export.h"
#include "net/base/network_change_notifier.h"

namespace net {

// NetworkChangeNotifier backed by HarmonyOS libnet_connection.so
// (OH_NetConn_RegisterDefaultNetConnCallback and related queries).
class NET_EXPORT NetworkChangeNotifierOhos : public NetworkChangeNotifier {
 public:
  NetworkChangeNotifierOhos();
  NetworkChangeNotifierOhos(const NetworkChangeNotifierOhos&) = delete;
  NetworkChangeNotifierOhos& operator=(const NetworkChangeNotifierOhos&) =
      delete;
  ~NetworkChangeNotifierOhos() override;

  static NetworkChangeCalculatorParams NetworkChangeCalculatorParamsOhos();
  static bool IsCallbackRegistered();
  static void NotifyChanges(bool notify_type,
                            bool notify_cost,
                            bool notify_ip,
                            bool refresh_dns);

 protected:
  // NetworkChangeNotifier overrides:
  ConnectionType GetCurrentConnectionType() const override;
  ConnectionCost GetCurrentConnectionCost() override;
};

}  // namespace net

#endif  // NET_BASE_NETWORK_CHANGE_NOTIFIER_OHOS_H_
