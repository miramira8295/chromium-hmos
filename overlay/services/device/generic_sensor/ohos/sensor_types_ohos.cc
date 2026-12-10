// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/device/generic_sensor/ohos/sensor_types_ohos.h"

#include <sensors/oh_sensor.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"

namespace device::ohos {

namespace {

// 200ms, the period the ArkWeb sensor adapter used.
constexpr double kDefaultSamplePeriodNs = 200000000.0;
constexpr double kNanosecondsPerSecond = 1000000000.0;
constexpr int64_t kDefaultMaxSamplingIntervalNs = 10'000'000'000LL;  // 10s (0.1Hz)
constexpr int64_t kMinClockPlausibilitySkewNs = -100'000'000LL;      // -100ms
constexpr int64_t kMaxClockPlausibilityAgeNs = 10'000'000'000LL;     // +10s

using CapabilitiesMap = std::map<Sensor_Type, SensorCapabilities>;

bool IsPlausibleSampleAgeNs(int64_t age_ns) {
  return age_ns >= kMinClockPlausibilitySkewNs &&
         age_ns <= kMaxClockPlausibilityAgeNs;
}

// Everything the platform reports.
//
// OH_Sensor_GetInfos is a two-call API: the first asks how many sensors there
// are, the second fills an array of that size. Preserve `allocated_count` for
// OH_Sensor_DestroyInfos even if the second OH_Sensor_GetInfos updates `count`.
CapabilitiesMap ReadCapabilities() {
  CapabilitiesMap capabilities;

  uint32_t count = 0;
  if (OH_Sensor_GetInfos(nullptr, &count) != SENSOR_SUCCESS || count == 0) {
    LOG(ERROR) << "OH_Sensor_GetInfos could not count the sensors";
    return capabilities;
  }

  const uint32_t allocated_count = count;
  Sensor_Info** infos = OH_Sensor_CreateInfos(allocated_count);
  if (!infos) {
    LOG(ERROR) << "OH_Sensor_CreateInfos returned null for "
               << allocated_count << " sensors";
    return capabilities;
  }
  if (OH_Sensor_GetInfos(infos, &count) != SENSOR_SUCCESS) {
    LOG(ERROR) << "OH_Sensor_GetInfos failed for " << allocated_count
               << " sensors";
    OH_Sensor_DestroyInfos(infos, allocated_count);
    return capabilities;
  }

  const uint32_t populated_count = std::min(count, allocated_count);
  for (uint32_t i = 0; i < populated_count; ++i) {
    Sensor_Type type;
    if (OH_SensorInfo_GetType(infos[i], &type) != SENSOR_SUCCESS) {
      continue;
    }
    int64_t min_ns = 0;
    int64_t max_ns = 0;
    if (OH_SensorInfo_GetMinSamplingInterval(infos[i], &min_ns) !=
            SENSOR_SUCCESS ||
        OH_SensorInfo_GetMaxSamplingInterval(infos[i], &max_ns) !=
            SENSOR_SUCCESS) {
      LOG(ERROR) << "Sensor " << type << " reports no sampling interval";
      continue;
    }
    if (auto normalized = NormalizeSensorCapabilities(min_ns, max_ns)) {
      capabilities[type] = *normalized;
    }
  }

  OH_Sensor_DestroyInfos(infos, allocated_count);
  return capabilities;
}

CapabilitiesMap& GetCapabilitiesCacheLocked() {
  static base::NoDestructor<CapabilitiesMap> cache;
  if (cache->empty()) {
    *cache = ReadCapabilities();
  }
  return *cache;
}

base::Lock& GetCapabilitiesLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

}  // namespace

std::optional<Sensor_Type> ToOhosSensorType(mojom::SensorType type) {
  switch (type) {
    case mojom::SensorType::ACCELEROMETER:
      return SENSOR_TYPE_ACCELEROMETER;
    case mojom::SensorType::LINEAR_ACCELERATION:
      return SENSOR_TYPE_LINEAR_ACCELERATION;
    case mojom::SensorType::GRAVITY:
      return SENSOR_TYPE_GRAVITY;
    case mojom::SensorType::GYROSCOPE:
      return SENSOR_TYPE_GYROSCOPE;
    case mojom::SensorType::MAGNETOMETER:
      return SENSOR_TYPE_MAGNETIC_FIELD;
    case mojom::SensorType::ABSOLUTE_ORIENTATION_EULER_ANGLES:
      // SENSOR_TYPE_ORIENTATION uses Z-X-Y Euler order; the provider fuses
      // X-Y-Z from ABSOLUTE_ORIENTATION_QUATERNION instead.
      return std::nullopt;
    case mojom::SensorType::ABSOLUTE_ORIENTATION_QUATERNION:
      return SENSOR_TYPE_ROTATION_VECTOR;
    case mojom::SensorType::RELATIVE_ORIENTATION_QUATERNION:
      return SENSOR_TYPE_GAME_ROTATION_VECTOR;
    case mojom::SensorType::RELATIVE_ORIENTATION_EULER_ANGLES:
      // No OHOS sensor reports this directly. The provider fuses it from the
      // quaternion above, which is what the other platforms do too.
      return std::nullopt;
    case mojom::SensorType::AMBIENT_LIGHT:
      // SENSOR_TYPE_AMBIENT_LIGHT exists, but AmbientLightSensor stays off
      // until the reading has been through the rounding the spec requires.
      return std::nullopt;
  }

  LOG(ERROR) << "Unknown Chromium sensor type " << static_cast<int>(type);
  return std::nullopt;
}

std::optional<SensorCapabilities> GetSensorCapabilities(Sensor_Type type) {
  base::AutoLock auto_lock(GetCapabilitiesLock());
  const CapabilitiesMap& capabilities = GetCapabilitiesCacheLocked();
  const auto it = capabilities.find(type);
  if (it == capabilities.end()) {
    return std::nullopt;
  }
  return it->second;
}

double DefaultSensorFrequencyHz() {
  return kNanosecondsPerSecond / kDefaultSamplePeriodNs;
}

int64_t ClampSamplingIntervalNs(double frequency_hz,
                                const SensorCapabilities& capabilities) {
  if (!std::isfinite(frequency_hz) || frequency_hz <= 0.0) {
    return capabilities.max_sampling_interval_ns;
  }
  const int64_t rounded =
      std::llround(kNanosecondsPerSecond / frequency_hz);
  return std::clamp(rounded, capabilities.min_sampling_interval_ns,
                    capabilities.max_sampling_interval_ns);
}

std::optional<SensorCapabilities> NormalizeSensorCapabilities(
    int64_t min_sampling_interval_ns,
    int64_t max_sampling_interval_ns) {
  if (min_sampling_interval_ns <= 0) {
    return std::nullopt;
  }
  SensorCapabilities entry;
  entry.min_sampling_interval_ns = min_sampling_interval_ns;
  entry.max_sampling_interval_ns =
      max_sampling_interval_ns > 0
          ? std::max(max_sampling_interval_ns, min_sampling_interval_ns)
          : std::max(min_sampling_interval_ns, kDefaultMaxSamplingIntervalNs);
  return entry;
}

double SensorTimestampNsToTimeTicksSeconds(int64_t timestamp_ns,
                                           int64_t boot_now_ns,
                                           int64_t mono_now_ns,
                                           base::TimeTicks now_ticks) {
  base::TimeTicks reading_ticks = now_ticks;
  if (timestamp_ns > 0) {
    const int64_t boot_age_ns = boot_now_ns - timestamp_ns;
    const int64_t mono_age_ns = mono_now_ns - timestamp_ns;
    const bool boot_ok = IsPlausibleSampleAgeNs(boot_age_ns);
    const bool mono_ok = IsPlausibleSampleAgeNs(mono_age_ns);
    if (boot_ok &&
        (!mono_ok || std::llabs(boot_age_ns) <= std::llabs(mono_age_ns))) {
      reading_ticks = now_ticks - base::Nanoseconds(boot_age_ns);
    } else if (mono_ok) {
      reading_ticks = now_ticks - base::Nanoseconds(mono_age_ns);
    }
  }
  return (reading_ticks - base::TimeTicks()).InSecondsF();
}

bool NormalizeSensorReadingValues(Sensor_Type type,
                                  const float* data,
                                  uint32_t length,
                                  double out_values[4]) {
  if (!data || length < 3) {
    return false;
  }
  out_values[0] = data[0];
  out_values[1] = data[1];
  out_values[2] = data[2];
  if (length >= 4) {
    out_values[3] = data[3];
  } else if (type == SENSOR_TYPE_ROTATION_VECTOR ||
             type == SENSOR_TYPE_GAME_ROTATION_VECTOR) {
    const double sum_sq = out_values[0] * out_values[0] +
                          out_values[1] * out_values[1] +
                          out_values[2] * out_values[2];
    out_values[3] = std::sqrt(std::max(0.0, 1.0 - sum_sq));
  } else {
    out_values[3] = 0.0;
  }
  return true;
}

}  // namespace device::ohos
