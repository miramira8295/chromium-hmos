// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/device/generic_sensor/ohos/sensor_types_ohos.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace device::ohos {
namespace {

void ExpectMapping(mojom::SensorType chromium_type, Sensor_Type ohos_type) {
  const std::optional<Sensor_Type> mapped = ToOhosSensorType(chromium_type);
  ASSERT_TRUE(mapped.has_value());
  EXPECT_EQ(*mapped, ohos_type);
}

TEST(SensorTypesOhosTest, MapsDirectSensorsByEnumerator) {
  ExpectMapping(mojom::SensorType::ACCELEROMETER, SENSOR_TYPE_ACCELEROMETER);
  ExpectMapping(mojom::SensorType::LINEAR_ACCELERATION,
                SENSOR_TYPE_LINEAR_ACCELERATION);
  ExpectMapping(mojom::SensorType::GRAVITY, SENSOR_TYPE_GRAVITY);
  ExpectMapping(mojom::SensorType::GYROSCOPE, SENSOR_TYPE_GYROSCOPE);
  ExpectMapping(mojom::SensorType::MAGNETOMETER, SENSOR_TYPE_MAGNETIC_FIELD);
  ExpectMapping(mojom::SensorType::ABSOLUTE_ORIENTATION_QUATERNION,
                SENSOR_TYPE_ROTATION_VECTOR);
  ExpectMapping(mojom::SensorType::RELATIVE_ORIENTATION_QUATERNION,
                SENSOR_TYPE_GAME_ROTATION_VECTOR);
}

TEST(SensorTypesOhosTest, LeavesFusedAndDisabledSensorsUnmapped) {
  EXPECT_FALSE(
      ToOhosSensorType(mojom::SensorType::ABSOLUTE_ORIENTATION_EULER_ANGLES)
          .has_value());
  EXPECT_FALSE(
      ToOhosSensorType(mojom::SensorType::RELATIVE_ORIENTATION_EULER_ANGLES)
          .has_value());
  EXPECT_FALSE(ToOhosSensorType(mojom::SensorType::AMBIENT_LIGHT).has_value());
}

TEST(SensorTypesOhosTest, RejectsUnknownChromiumSensorType) {
  EXPECT_FALSE(
      ToOhosSensorType(static_cast<mojom::SensorType>(100)).has_value());
}

TEST(SensorTypesOhosTest, UsesArkWebDefaultFrequency) {
  EXPECT_DOUBLE_EQ(DefaultSensorFrequencyHz(), 5.0);
}

TEST(SensorTypesOhosTest, ClampsSamplingIntervalWithinBounds) {
  SensorCapabilities caps{15'000'000LL, 200'000'000LL};
  const double max_freq = 1'000'000'000.0 / 15'000'000.0;
  EXPECT_EQ(ClampSamplingIntervalNs(max_freq, caps), 15'000'000LL);
  EXPECT_EQ(ClampSamplingIntervalNs(1000.0, caps), 15'000'000LL);
  EXPECT_EQ(ClampSamplingIntervalNs(1.0, caps), 200'000'000LL);
}

TEST(SensorTypesOhosTest, NormalizesCapabilitiesWithZeroMaxInterval) {
  EXPECT_FALSE(NormalizeSensorCapabilities(0, 100'000).has_value());
  auto normalized = NormalizeSensorCapabilities(5'000'000LL, 0);
  ASSERT_TRUE(normalized.has_value());
  EXPECT_EQ(normalized->min_sampling_interval_ns, 5'000'000LL);
  EXPECT_GE(normalized->max_sampling_interval_ns, 5'000'000LL);
}

TEST(SensorTypesOhosTest, ConvertsBootTimeTimestampToTimeTicksSeconds) {
  const base::TimeTicks ticks =
      base::TimeTicks() + base::Seconds(1000);
  const int64_t mono_now_ns = 1'000'000'000'000LL;
  // Simulate 2 hours of deep sleep since boot.
  const int64_t boot_now_ns = 8'200'000'000'000LL;
  const int64_t sample_ns = boot_now_ns - 5'000'000LL;  // 5 ms ago
  const double seconds = SensorTimestampNsToTimeTicksSeconds(
      sample_ns, boot_now_ns, mono_now_ns, ticks);
  EXPECT_NEAR(seconds, 999.995, 1e-6);
}

TEST(SensorTypesOhosTest, NormalizesRotationVector3And5FloatPayloads) {
  double out[4] = {};
  const float five_vals[5] = {0.1f, 0.2f, 0.3f, 0.9f, 0.05f};
  ASSERT_TRUE(NormalizeSensorReadingValues(
      SENSOR_TYPE_ROTATION_VECTOR, five_vals, 5, out));
  EXPECT_NEAR(out[3], 0.9, 1e-6);

  const float three_vals[3] = {0.0f, 0.6f, 0.0f};
  ASSERT_TRUE(NormalizeSensorReadingValues(
      SENSOR_TYPE_ROTATION_VECTOR, three_vals, 3, out));
  EXPECT_NEAR(out[3], 0.8, 1e-6);
}

}  // namespace
}  // namespace device::ohos
