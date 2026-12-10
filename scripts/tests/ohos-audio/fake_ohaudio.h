// Minimal host declarations for the OHAudio ABI exercised by the route tests.
#pragma once

#include <cstdint>

struct OH_AudioRoutingManager {};
struct OH_AudioDeviceEnhanceManager {};
struct OH_AudioCapturer {};
struct OH_AudioRenderer {};

enum OH_AudioCommon_Result {
  AUDIOCOMMON_RESULT_SUCCESS = 0,
  AUDIOCOMMON_RESULT_ERROR_INVALID_PARAM = 6800101,
  AUDIOCOMMON_RESULT_ERROR_SYSTEM = 6800301
};
enum OH_AudioDevice_Usage {
  AUDIO_DEVICE_USAGE_MEDIA_OUTPUT = 1,
  AUDIO_DEVICE_USAGE_MEDIA_INPUT = 2,
  AUDIO_DEVICE_USAGE_CALL_OUTPUT = 4,
  AUDIO_DEVICE_USAGE_CALL_INPUT = 8
};
enum OH_AudioDevice_Role {
  AUDIO_DEVICE_ROLE_INPUT = 1,
  AUDIO_DEVICE_ROLE_OUTPUT = 2
};
enum OH_AudioChannelLayout : uint64_t {
  CH_LAYOUT_UNKNOWN = 0, CH_LAYOUT_MONO = 0x4, CH_LAYOUT_STEREO = 0x3,
  CH_LAYOUT_2POINT1 = 0xb, CH_LAYOUT_SURROUND = 0x7, CH_LAYOUT_3POINT1 = 0xf,
  CH_LAYOUT_4POINT0 = 0x107, CH_LAYOUT_QUAD_SIDE = 0x603, CH_LAYOUT_QUAD = 0x33,
  CH_LAYOUT_5POINT0 = 0x607, CH_LAYOUT_5POINT0_BACK = 0x37,
  CH_LAYOUT_5POINT1 = 0x60f, CH_LAYOUT_5POINT1_BACK = 0x3f, CH_LAYOUT_7POINT1 = 0x63f
};
enum OH_AudioDevice_Type {
  AUDIO_DEVICE_TYPE_INVALID = 0, AUDIO_DEVICE_TYPE_EARPIECE = 1,
  AUDIO_DEVICE_TYPE_SPEAKER = 2, AUDIO_DEVICE_TYPE_WIRED_HEADSET = 3,
  AUDIO_DEVICE_TYPE_WIRED_HEADPHONES = 4, AUDIO_DEVICE_TYPE_BLUETOOTH_SCO = 7,
  AUDIO_DEVICE_TYPE_BLUETOOTH_A2DP = 8, AUDIO_DEVICE_TYPE_MIC = 15,
  AUDIO_DEVICE_TYPE_USB_HEADSET = 22, AUDIO_DEVICE_TYPE_DISPLAY_PORT = 23,
  AUDIO_DEVICE_TYPE_REMOTE_CAST = 24, AUDIO_DEVICE_TYPE_USB_DEVICE = 25,
  AUDIO_DEVICE_TYPE_ACCESSORY = 26, AUDIO_DEVICE_TYPE_HDMI = 27,
  AUDIO_DEVICE_TYPE_LINE_DIGITAL = 28, AUDIO_DEVICE_TYPE_HEARING_AID = 30,
  AUDIO_DEVICE_TYPE_NEARLINK = 31
};
enum OH_AudioStream_SourceType {
  AUDIOSTREAM_SOURCE_TYPE_MIC = 0, AUDIOSTREAM_SOURCE_TYPE_VOICE_COMMUNICATION = 7
};
enum OH_AudioStream_Usage { AUDIOSTREAM_USAGE_MUSIC = 1 };
enum OH_AudioDevice_BlockStatus { AUDIO_DEVICE_UNBLOCKED = 0, AUDIO_DEVICE_BLOCKED = 1 };

struct OH_AudioDeviceDescriptor {
  unsigned id;
  const char* display_name;
  const char* name;
  OH_AudioDevice_Role role;
  OH_AudioDevice_Type type = AUDIO_DEVICE_TYPE_INVALID;
};
struct OH_AudioDeviceDescriptorArray {
  uint32_t size;
  OH_AudioDeviceDescriptor** descriptors;
};

extern "C" {
OH_AudioCommon_Result OH_AudioManager_GetAudioRoutingManager(
    OH_AudioRoutingManager**);
OH_AudioCommon_Result OH_AudioRoutingManager_GetAvailableDevices(
    OH_AudioRoutingManager*,
    OH_AudioDevice_Usage,
    OH_AudioDeviceDescriptorArray**);
OH_AudioCommon_Result OH_AudioRoutingManager_GetPreferredInputDevice(
    OH_AudioRoutingManager*, OH_AudioStream_SourceType, OH_AudioDeviceDescriptorArray**);
OH_AudioCommon_Result OH_AudioRoutingManager_GetPreferredOutputDevice(
    OH_AudioRoutingManager*, OH_AudioStream_Usage, OH_AudioDeviceDescriptorArray**);
OH_AudioCommon_Result OH_AudioDeviceDescriptor_GetDeviceType(
    OH_AudioDeviceDescriptor*, OH_AudioDevice_Type*);
OH_AudioCommon_Result OH_AudioRoutingManager_ReleaseDevices(
    OH_AudioRoutingManager*,
    OH_AudioDeviceDescriptorArray*);
OH_AudioCommon_Result OH_AudioDeviceDescriptor_GetDeviceId(
    OH_AudioDeviceDescriptor*,
    uint32_t*);
OH_AudioCommon_Result OH_AudioDeviceDescriptor_GetDeviceRole(
    OH_AudioDeviceDescriptor*,
    OH_AudioDevice_Role*);
OH_AudioCommon_Result OH_AudioDeviceDescriptor_GetDeviceDisplayName(
    OH_AudioDeviceDescriptor*,
    char**);
OH_AudioCommon_Result OH_AudioDeviceDescriptor_GetDeviceName(
    OH_AudioDeviceDescriptor*,
    char**);
OH_AudioCommon_Result OH_AudioManager_GetAudioDeviceEnhanceManager(
    OH_AudioDeviceEnhanceManager**);
OH_AudioCommon_Result OH_AudioDeviceEnhanceManager_IsEnhancedRoutingSupported(
    OH_AudioDeviceEnhanceManager*,
    bool*);
OH_AudioCommon_Result
OH_AudioDeviceEnhanceManager_SelectInputDeviceForAudioCapturer(
    OH_AudioDeviceEnhanceManager*,
    OH_AudioCapturer*,
    OH_AudioDeviceDescriptor*);
OH_AudioCommon_Result
OH_AudioDeviceEnhanceManager_SelectOutputDeviceForAudioRenderer(
    OH_AudioDeviceEnhanceManager*,
    OH_AudioRenderer*,
    OH_AudioDeviceDescriptor*);
}
