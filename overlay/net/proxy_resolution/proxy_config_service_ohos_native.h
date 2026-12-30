// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef NET_PROXY_RESOLUTION_PROXY_CONFIG_SERVICE_OHOS_NATIVE_H_
#define NET_PROXY_RESOLUTION_PROXY_CONFIG_SERVICE_OHOS_NATIVE_H_

#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "net/base/network_change_notifier.h"
#include "net/proxy_resolution/proxy_config_service.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"

namespace net {

// Chrome-shell system proxy source. It uses public NetManager APIs and does
// not depend on the NWeb embedder/adapter singleton being initialized.
class NET_EXPORT ProxyConfigServiceOHOSNative
    : public ProxyConfigService,
      public NetworkChangeNotifier::IPAddressObserver {
 public:
  ProxyConfigServiceOHOSNative(
      scoped_refptr<base::SequencedTaskRunner> main_task_runner,
      const NetworkTrafficAnnotationTag& traffic_annotation);
  ~ProxyConfigServiceOHOSNative() override;

  ProxyConfigServiceOHOSNative(const ProxyConfigServiceOHOSNative&) = delete;
  ProxyConfigServiceOHOSNative& operator=(const ProxyConfigServiceOHOSNative&) =
      delete;

  void AddObserver(Observer* observer) override;
  void RemoveObserver(Observer* observer) override;
  ConfigAvailability GetLatestProxyConfig(
      ProxyConfigWithAnnotation* config) override;
  void OnLazyPoll() override;
  bool UsesPolling() override;
  void OnIPAddressChanged(
      NetworkChangeNotifier::IPAddressChangeType change_type) override;

 private:
  void RequestRefresh();
  void StartRefresh();
  void OnRefreshComplete(ProxyConfigWithAnnotation updated);

  scoped_refptr<base::SequencedTaskRunner> main_task_runner_;
  scoped_refptr<base::SequencedTaskRunner> query_task_runner_;
  const MutableNetworkTrafficAnnotationTag traffic_annotation_;
  ProxyConfigWithAnnotation config_;
  bool has_config_ = false;
  bool refresh_in_flight_ = false;
  bool refresh_pending_ = false;
  base::TimeTicks last_poll_time_;
  base::ObserverList<Observer>::Unchecked observers_;
  base::WeakPtrFactory<ProxyConfigServiceOHOSNative> weak_factory_{this};
};

}  // namespace net
#endif  // NET_PROXY_RESOLUTION_PROXY_CONFIG_SERVICE_OHOS_NATIVE_H_
