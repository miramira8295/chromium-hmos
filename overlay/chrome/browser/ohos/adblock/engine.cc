// Copyright 2026 The Chromium Authors. BSD-style license in LICENSE.
#include "chrome/browser/ohos/adblock/engine.h"
#include <dlfcn.h>
#include <string>
#include <string_view>
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/task/sequenced_task_runner.h"
namespace chrome::ohos::adblock {
namespace {
constexpr size_t kMaxCacheBytes = 64 * 1024 * 1024;
struct Api {
  // Deliberately separate DSO: Chromium and Cargo must not share Rust runtime
  // or allocator symbols.
  void* library = dlopen("liblumie_adblock.so", RTLD_NOW | RTLD_LOCAL);
  using Version = uint32_t (*)();
  Version version = library ? reinterpret_cast<Version>(
                                  dlsym(library, "lumie_adblock_abi_version"))
                            : nullptr;
  using Compile = void* (*)(const char*, size_t, char**);
  using CompileCached = void* (*)(const char*,
                                  size_t,
                                  const uint8_t*,
                                  size_t,
                                  char**,
                                  uint8_t**,
                                  size_t*);
  using Query = char* (*)(const void*, const char*, size_t);
  using Free = void (*)(void*);
  using FreeString = void (*)(char*);
  using FreeBytes = void (*)(uint8_t*, size_t);
  Compile compile =
      library
          ? reinterpret_cast<Compile>(dlsym(library, "lumie_adblock_compile"))
          : nullptr;
  CompileCached compile_cached =
      library ? reinterpret_cast<CompileCached>(
                    dlsym(library, "lumie_adblock_compile_cached"))
              : nullptr;
  Query query =
      library ? reinterpret_cast<Query>(dlsym(library, "lumie_adblock_query"))
              : nullptr;
  Free free = library
                  ? reinterpret_cast<Free>(dlsym(library, "lumie_adblock_free"))
                  : nullptr;
  FreeString free_string =
      library ? reinterpret_cast<FreeString>(
                    dlsym(library, "lumie_adblock_free_string"))
              : nullptr;
  FreeBytes free_bytes =
      library ? reinterpret_cast<FreeBytes>(
                    dlsym(library, "lumie_adblock_free_bytes"))
              : nullptr;
  bool valid() const {
    return version && version() == 2 && compile && query && free && free_string;
  }
};
Api& GetApi() {
  static Api api;
  return api;
}
base::DictValue Decode(char* result) {
  if (!result)
    return {};
  auto value = base::JSONReader::ReadDict(result, base::JSON_PARSE_RFC);
  GetApi().free_string(result);
  return value ? std::move(*value) : base::DictValue();
}
}  // namespace
std::shared_ptr<Engine> Engine::Compile(const base::DictValue& input,
                                        base::DictValue* info) {
  return Compile(input, base::FilePath(), info);
}
std::shared_ptr<Engine> Engine::Compile(const base::DictValue& input,
                                        const base::FilePath& cache_path,
                                        base::DictValue* info) {
  auto& api = GetApi();
  if (!api.valid()) {
    info->Set("reason", "engineUnavailable");
    return nullptr;
  }
  std::string json;
  if (!base::JSONWriter::Write(input, &json))
    return nullptr;
  char* raw_info = nullptr;
  void* handle = nullptr;
  if (!cache_path.empty() && api.compile_cached && api.free_bytes) {
    std::string cached;
    base::ReadFileToStringWithMaxSize(cache_path, &cached, kMaxCacheBytes);
    uint8_t* new_cache = nullptr;
    size_t new_cache_len = 0;
    handle = api.compile_cached(
        json.data(), json.size(),
        cached.empty() ? nullptr : reinterpret_cast<const uint8_t*>(cached.data()),
        cached.size(), &raw_info, &new_cache, &new_cache_len);
    if (handle && new_cache && new_cache_len > 0) {
      base::ImportantFileWriter::WriteFileAtomically(
          cache_path,
          std::string_view(reinterpret_cast<const char*>(new_cache),
                           new_cache_len));
    }
    if (new_cache) {
      api.free_bytes(new_cache, new_cache_len);
    }
  } else {
    handle = api.compile(json.data(), json.size(), &raw_info);
  }
  *info = Decode(raw_info);
  if (!handle)
    return nullptr;
  auto runner = base::SequencedTaskRunner::GetCurrentDefault();
  return std::shared_ptr<Engine>(new Engine(handle), [runner](Engine* engine) {
    runner->DeleteSoon(FROM_HERE, engine);
  });
}
Engine::~Engine() {
  GetApi().free(handle_);
}
base::DictValue Engine::Query(const base::DictValue& input) const {
  std::string json;
  if (!base::JSONWriter::Write(input, &json))
    return {};
  return Decode(GetApi().query(handle_, json.data(), json.size()));
}
}  // namespace chrome::ohos::adblock
