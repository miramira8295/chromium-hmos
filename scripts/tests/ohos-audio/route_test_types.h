// Host-only declarations for Chromium callback utilities used by the stream
// templates in ohos_audio_route.h. The routing tests do not construct streams.
#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <utility>

#define GUARDED_BY(lock)
#define FROM_HERE __LINE__

template <typename T>
using scoped_refptr = std::shared_ptr<T>;
template <typename T>
class raw_ptr {
 public:
  raw_ptr(T*);
  T* get() const;
  raw_ptr& operator=(T*);
};

namespace base {
using Lock = std::mutex;
using AutoLock = std::lock_guard<Lock>;
inline auto Seconds(int seconds) { return std::chrono::seconds(seconds); }
template <typename Fn, typename Arg>
auto BindOnce(Fn fn, Arg arg) {
  return [fn, arg = std::move(arg)]() mutable { fn(std::move(arg)); };
}
class SingleThreadTaskRunner {
 public:
  template <typename Callback>
  void PostDelayedTask(int, Callback, std::chrono::seconds);
};
}  // namespace base

namespace media {
enum ChannelLayout {
  CHANNEL_LAYOUT_NONE = 0, CHANNEL_LAYOUT_MONO = 2, CHANNEL_LAYOUT_STEREO = 3,
  CHANNEL_LAYOUT_SURROUND = 5, CHANNEL_LAYOUT_4_0 = 6, CHANNEL_LAYOUT_2_2 = 7,
  CHANNEL_LAYOUT_QUAD = 8, CHANNEL_LAYOUT_5_0 = 9, CHANNEL_LAYOUT_5_1 = 10,
  CHANNEL_LAYOUT_5_0_BACK = 11, CHANNEL_LAYOUT_5_1_BACK = 12,
  CHANNEL_LAYOUT_7_1 = 14, CHANNEL_LAYOUT_2POINT1 = 17, CHANNEL_LAYOUT_3_1 = 18
};
}  // namespace media
