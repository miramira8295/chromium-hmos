// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "net/proxy_resolution/proxy_config_service_ohos_native.h"

#include <dlfcn.h>
#include <network/netmanager/net_connection.h>
#include <string.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/task/thread_pool.h"
#include "net/base/proxy_server.h"
#include "net/proxy_resolution/proxy_config.h"
#include "url/gurl.h"

namespace net {
namespace {

constexpr base::TimeDelta kLazyPollInterval = base::Seconds(10);
constexpr size_t kMaxPacUrlLength = 4096;

template <size_t N>
std::string ReadTrimmedNativeString(const char (&value)[N]) {
  std::string raw(std::begin(value),
                  std::find(std::begin(value), std::end(value), '\0'));
  base::TrimWhitespaceASCII(raw, base::TRIM_ALL, &raw);
  return raw;
}

using GetPacUrlFn = NetConn_ErrorCode (*)(char*);

GetPacUrlFn ResolveGetPacUrl() {
  static GetPacUrlFn fn = reinterpret_cast<GetPacUrlFn>(
      dlsym(RTLD_DEFAULT, "OH_NetConn_GetPacUrl"));
  return fn;
}

ProxyConfigWithAnnotation ReadSystemProxy(
    const MutableNetworkTrafficAnnotationTag& mutable_annotation) {
  const NetworkTrafficAnnotationTag traffic_annotation(mutable_annotation);
  ProxyConfig result;
  result.set_from_system(true);

  if (GetPacUrlFn get_pac_url = ResolveGetPacUrl()) {
    std::vector<char> pac_buf(kMaxPacUrlLength, '\0');
    if (get_pac_url(pac_buf.data()) == NETCONN_SUCCESS) {
      std::string pac_str(pac_buf.data(),
                          strnlen(pac_buf.data(), pac_buf.size()));
      base::TrimWhitespaceASCII(pac_str, base::TRIM_ALL, &pac_str);
      if (!pac_str.empty()) {
        GURL pac_gurl(pac_str);
        if (pac_gurl.is_valid() &&
            (pac_gurl.SchemeIsHTTPOrHTTPS() || pac_gurl.SchemeIs("data"))) {
          result.set_pac_url(pac_gurl);
          return ProxyConfigWithAnnotation(result, traffic_annotation);
        }
      }
    }
  }

  auto native_proxy = std::make_unique<NetConn_HttpProxy>();
  // A failed system query must not silently bypass a configured proxy, but
  // keep loopback reachable without forcing localhost into the blackhole.
  if (OH_NetConn_GetDefaultHttpProxy(native_proxy.get()) != 0) {
    result.proxy_rules().ParseFromString("http://127.0.0.1:9");
    return ProxyConfigWithAnnotation(result, traffic_annotation);
  }
  const std::string host = ReadTrimmedNativeString(native_proxy->host);
  // NetManager uses an empty host (or 'NONE') for an unset proxy.
  if (!host.empty() && !base::EqualsCaseInsensitiveASCII(host, "NONE")) {
    const auto proxy = ProxyServer::FromSchemeHostAndPort(
        ProxyServer::SCHEME_HTTP, host, native_proxy->port);
    if (proxy.is_valid() && native_proxy->port > 0) {
      result.proxy_rules().type = ProxyConfig::ProxyRules::Type::PROXY_LIST;
      result.proxy_rules().single_proxies.SetSingleProxyServer(proxy);
      const size_t count = static_cast<size_t>(std::clamp(
          native_proxy->exclusionListSize, 0, NETCONN_MAX_EXCLUSION_SIZE));
      for (const auto& entry :
           base::span(native_proxy->exclusionList).first(count)) {
        const std::string raw_rule = ReadTrimmedNativeString(entry);
        for (const auto& token :
             base::SplitString(raw_rule, ",; \t\r\n", base::TRIM_WHITESPACE,
                               base::SPLIT_WANT_NONEMPTY)) {
          result.proxy_rules().bypass_rules.AddRuleFromString(token);
        }
      }
    } else {
      result.proxy_rules().ParseFromString("http://127.0.0.1:9");
    }
  }
  return ProxyConfigWithAnnotation(result, traffic_annotation);
}

class AppHttpProxyBridge {
 public:
  static AppHttpProxyBridge* GetInstance() {
    static base::NoDestructor<AppHttpProxyBridge> instance;
    return instance.get();
  }

  void AddListener(ProxyConfigServiceOHOSNative* key,
                   scoped_refptr<base::SequencedTaskRunner> task_runner,
                   base::RepeatingClosure callback) {
    bool should_register = false;
    {
      base::AutoLock lock(lock_);
      listeners_.push_back({key, std::move(task_runner), std::move(callback)});
      if (!registered_ && !registering_) {
        registering_ = true;
        should_register = true;
      }
    }
    if (!should_register) {
      return;
    }
    uint32_t callback_id = 0;
    const int32_t rv =
        OH_NetConn_RegisterAppHttpProxyCallback(&OnAppHttpProxyChanged,
                                                &callback_id);
    uint32_t id_to_unregister = 0;
    {
      base::AutoLock lock(lock_);
      registering_ = false;
      if (rv == NETCONN_SUCCESS) {
        if (listeners_.empty()) {
          id_to_unregister = callback_id;
        } else {
          registered_ = true;
          callback_id_ = callback_id;
        }
      }
    }
    if (id_to_unregister != 0) {
      OH_NetConn_UnregisterAppHttpProxyCallback(id_to_unregister);
    }
  }

  void RemoveListener(ProxyConfigServiceOHOSNative* key) {
    uint32_t id_to_unregister = 0;
    {
      base::AutoLock lock(lock_);
      std::erase_if(listeners_,
                    [key](const Listener& entry) { return entry.key == key; });
      if (listeners_.empty() && registered_) {
        registered_ = false;
        id_to_unregister = callback_id_;
        callback_id_ = 0;
      }
    }
    if (id_to_unregister != 0) {
      OH_NetConn_UnregisterAppHttpProxyCallback(id_to_unregister);
    }
  }

 private:
  struct Listener {
    raw_ptr<ProxyConfigServiceOHOSNative> key;
    scoped_refptr<base::SequencedTaskRunner> task_runner;
    base::RepeatingClosure callback;
  };

  static void OnAppHttpProxyChanged(NetConn_HttpProxy*) {
    GetInstance()->Notify();
  }

  void Notify() {
    std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>,
                          base::RepeatingClosure>>
        snapshot;
    {
      base::AutoLock lock(lock_);
      snapshot.reserve(listeners_.size());
      for (const auto& entry : listeners_) {
        snapshot.emplace_back(entry.task_runner, entry.callback);
      }
    }
    for (auto& [task_runner, callback] : snapshot) {
      task_runner->PostTask(FROM_HERE, std::move(callback));
    }
  }

  base::Lock lock_;
  std::vector<Listener> listeners_ GUARDED_BY(lock_);
  bool registered_ GUARDED_BY(lock_) = false;
  bool registering_ GUARDED_BY(lock_) = false;
  uint32_t callback_id_ GUARDED_BY(lock_) = 0;
};

}  // namespace

ProxyConfigServiceOHOSNative::ProxyConfigServiceOHOSNative(
    scoped_refptr<base::SequencedTaskRunner> main_task_runner,
    const NetworkTrafficAnnotationTag& traffic_annotation)
    : main_task_runner_(std::move(main_task_runner)),
      query_task_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
           base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN})),
      traffic_annotation_(traffic_annotation) {
  if (!main_task_runner_) {
    main_task_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
  }
  NetworkChangeNotifier::AddIPAddressObserver(this);
  AppHttpProxyBridge::GetInstance()->AddListener(
      this, main_task_runner_,
      base::BindRepeating(&ProxyConfigServiceOHOSNative::RequestRefresh,
                          weak_factory_.GetWeakPtr()));
  StartRefresh();
}

ProxyConfigServiceOHOSNative::~ProxyConfigServiceOHOSNative() {
  AppHttpProxyBridge::GetInstance()->RemoveListener(this);
  NetworkChangeNotifier::RemoveIPAddressObserver(this);
}

void ProxyConfigServiceOHOSNative::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void ProxyConfigServiceOHOSNative::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

ProxyConfigService::ConfigAvailability
ProxyConfigServiceOHOSNative::GetLatestProxyConfig(
    ProxyConfigWithAnnotation* config) {
  if (!has_config_) {
    return CONFIG_PENDING;
  }
  *config = config_;
  return CONFIG_VALID;
}

bool ProxyConfigServiceOHOSNative::UsesPolling() {
  return true;
}

void ProxyConfigServiceOHOSNative::OnLazyPoll() {
  const base::TimeTicks now = base::TimeTicks::Now();
  if (!last_poll_time_.is_null() && now - last_poll_time_ < kLazyPollInterval) {
    return;
  }
  last_poll_time_ = now;
  RequestRefresh();
}

void ProxyConfigServiceOHOSNative::OnIPAddressChanged(
    NetworkChangeNotifier::IPAddressChangeType) {
  RequestRefresh();
}

void ProxyConfigServiceOHOSNative::RequestRefresh() {
  if (!main_task_runner_->RunsTasksInCurrentSequence()) {
    main_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&ProxyConfigServiceOHOSNative::RequestRefresh,
                                  weak_factory_.GetWeakPtr()));
    return;
  }
  if (refresh_in_flight_) {
    refresh_pending_ = true;
    return;
  }
  StartRefresh();
}

void ProxyConfigServiceOHOSNative::StartRefresh() {
  refresh_in_flight_ = true;
  refresh_pending_ = false;
  last_poll_time_ = base::TimeTicks::Now();
  query_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&ReadSystemProxy, traffic_annotation_),
      base::BindOnce(&ProxyConfigServiceOHOSNative::OnRefreshComplete,
                     weak_factory_.GetWeakPtr()));
}

void ProxyConfigServiceOHOSNative::OnRefreshComplete(
    ProxyConfigWithAnnotation updated) {
  refresh_in_flight_ = false;
  const bool changed = !has_config_ || !updated.value().Equals(config_.value());
  has_config_ = true;
  if (changed) {
    config_ = std::move(updated);
    for (auto& observer : observers_) {
      observer.OnProxyConfigChanged(config_, CONFIG_VALID);
    }
  }
  if (refresh_pending_) {
    StartRefresh();
  }
}

}  // namespace net
