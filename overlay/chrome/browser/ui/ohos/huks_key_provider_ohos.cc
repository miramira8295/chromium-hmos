// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/ohos/huks_key_provider_ohos.h"

#include <huks/native_huks_api.h>
#include <huks/native_huks_param.h>
#include <huks/native_huks_type.h>

#include <array>
#include <atomic>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/base_paths.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/path_service.h"
#include "base/rand_util.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/threading/scoped_blocking_call.h"
#include "chrome/common/chrome_paths.h"
#include "components/os_crypt/async/common/algorithm.mojom.h"

namespace chrome::ohos {

namespace {

// The tag OSCrypt writes in front of anything this key encrypted. Data written
// by PosixKeyProvider carries "v10" and stays readable, which is what lets the
// two coexist while old values are re-encrypted.
constexpr char kHuksTag[] = "ohv1";

// The key HUKS holds and never hands out. One per app; deleting the app takes
// it with it, which also makes the wrapped file on disk permanently useless.
constexpr char kHuksAlias[] = "chromium_oscrypt_v1";

constexpr size_t kKeyBytes = 32;    // AES-256, matching Encryptor::Key.
constexpr size_t kNonceBytes = 12;  // GCM.
constexpr size_t kAeTagBytes = 16;

// Where the wrapped key lives.
//
// The user data directory, which is the one the shell passes on the command
// line and the one the app can write to. DIR_HOME was the first choice --
// per-installation rather than per-profile, which is what this key is -- but
// on a device it is not a directory this app may write to, so every start
// made a new wrapping key, failed to store what it wrapped, and lost every
// password saved in the run before.
base::FilePath WrappedKeyPath() {
  base::FilePath dir;
  if (!base::PathService::Get(chrome::DIR_USER_DATA, &dir) &&
      !base::PathService::Get(base::DIR_HOME, &dir)) {
    return base::FilePath();
  }
  return dir.AppendASCII("oscrypt_key.huks");
}

OH_Huks_Blob ToBlob(base::span<const uint8_t> bytes) {
  return OH_Huks_Blob{static_cast<uint32_t>(bytes.size()),
                      const_cast<uint8_t*>(bytes.data())};
}

OH_Huks_Blob AliasBlob() {
  return OH_Huks_Blob{
      static_cast<uint32_t>(sizeof(kHuksAlias) - 1),
      const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(kHuksAlias))};
}

bool Ok(OH_Huks_Result result) {
  return result.errorCode == OH_HUKS_SUCCESS;
}

// Builds a parameter set and hands ownership to the caller, or null.
struct ParamSetDeleter {
  void operator()(OH_Huks_ParamSet* set) const { OH_Huks_FreeParamSet(&set); }
};
using ScopedParamSet = std::unique_ptr<OH_Huks_ParamSet, ParamSetDeleter>;

ScopedParamSet BuildParams(base::span<const OH_Huks_Param> params) {
  OH_Huks_ParamSet* set = nullptr;
  if (!Ok(OH_Huks_InitParamSet(&set))) {
    return nullptr;
  }
  ScopedParamSet scoped(set);
  if (!Ok(OH_Huks_AddParams(scoped.get(),
                            const_cast<OH_Huks_Param*>(params.data()),
                            static_cast<uint32_t>(params.size())))) {
    return nullptr;
  }
  OH_Huks_ParamSet* built = scoped.release();
  if (!Ok(OH_Huks_BuildParamSet(&built))) {
    OH_Huks_FreeParamSet(&built);
    return nullptr;
  }
  return ScopedParamSet(built);
}

// Legacy tag & key duplicated from os_crypt_async::PosixKeyProvider so old
// "v10" values stay readable while new writes never fall back to it.
constexpr char kLegacyV10Tag[] = "v10";
constexpr auto kLegacyV10Key =
    std::to_array<uint8_t>({0xfd, 0x62, 0x1f, 0xe5, 0xa2, 0xb4, 0x02, 0x53,
                            0x9d, 0xfa, 0x14, 0x7c, 0xa9, 0x27, 0x27, 0x78});

// Set when the wrapped key was permanently unreadable and replaced with a new
// one. Written on a ThreadPool worker and read/consumed on the UI thread.
std::atomic<bool> g_key_was_replaced{false};

// Set once LoadOrCreateKey() successfully loads or creates a HUKS-wrapped key.
std::atomic<bool> g_huks_protected{false};

// Queries whether the wrapping key exists in HUKS. Returns the raw HUKS error
// code so callers can distinguish missing key from transient service failures.
int32_t CheckHuksKeyExists() {
  OH_Huks_Blob alias = AliasBlob();
  return OH_Huks_IsKeyItemExist(&alias, nullptr).errorCode;
}

// Creates the wrapping key if this device does not have one yet.
//
// Deliberately without any user-authentication tag: this key is opened once
// at startup, and requiring a face or a fingerprint for that would put a
// prompt in front of the browser every time it launches. Authentication
// before a password is shown or filled is a separate layer -- the
// DeviceAuthenticator -- and the two are kept apart on purpose.
bool GenerateHuksKey() {
  OH_Huks_Blob alias = AliasBlob();
  const std::array<OH_Huks_Param, 5> params = {{
      {.tag = OH_HUKS_TAG_ALGORITHM, .uint32Param = OH_HUKS_ALG_AES},
      {.tag = OH_HUKS_TAG_KEY_SIZE, .uint32Param = OH_HUKS_AES_KEY_SIZE_256},
      {.tag = OH_HUKS_TAG_PURPOSE,
       .uint32Param = OH_HUKS_KEY_PURPOSE_ENCRYPT | OH_HUKS_KEY_PURPOSE_DECRYPT},
      {.tag = OH_HUKS_TAG_BLOCK_MODE, .uint32Param = OH_HUKS_MODE_GCM},
      {.tag = OH_HUKS_TAG_PADDING, .uint32Param = OH_HUKS_PADDING_NONE},
  }};
  ScopedParamSet set = BuildParams(params);
  if (!set) {
    return false;
  }
  const OH_Huks_Result result =
      OH_Huks_GenerateKeyItem(&alias, set.get(), nullptr);
  if (!Ok(result)) {
    LOG(ERROR) << "OHOS HUKS: could not create the wrapping key, error "
               << result.errorCode;
    return false;
  }
  LOG(WARNING) << "OHOS HUKS: created the wrapping key";
  return true;
}

struct TransformResult {
  std::optional<std::vector<uint8_t>> data;
  int32_t error_code = OH_HUKS_SUCCESS;
};

// One pass of AES-GCM through HUKS. `purpose` decides the direction.
TransformResult Transform(uint32_t purpose,
                          base::span<const uint8_t> nonce,
                          base::span<const uint8_t> input,
                          base::span<const uint8_t> ae_tag) {
  std::vector<OH_Huks_Param> params = {
      {.tag = OH_HUKS_TAG_ALGORITHM, .uint32Param = OH_HUKS_ALG_AES},
      {.tag = OH_HUKS_TAG_KEY_SIZE, .uint32Param = OH_HUKS_AES_KEY_SIZE_256},
      {.tag = OH_HUKS_TAG_PURPOSE, .uint32Param = purpose},
      {.tag = OH_HUKS_TAG_BLOCK_MODE, .uint32Param = OH_HUKS_MODE_GCM},
      {.tag = OH_HUKS_TAG_PADDING, .uint32Param = OH_HUKS_PADDING_NONE},
      {.tag = OH_HUKS_TAG_NONCE, .blob = ToBlob(nonce)},
  };
  if (purpose == OH_HUKS_KEY_PURPOSE_DECRYPT) {
    params.push_back({.tag = OH_HUKS_TAG_AE_TAG, .blob = ToBlob(ae_tag)});
  }
  ScopedParamSet set = BuildParams(params);
  if (!set) {
    return {std::nullopt, OH_HUKS_ERR_CODE_INTERNAL_ERROR};
  }

  std::array<uint8_t, 64> handle_bytes = {};
  OH_Huks_Blob handle{static_cast<uint32_t>(handle_bytes.size()),
                      handle_bytes.data()};
  OH_Huks_Blob alias = AliasBlob();
  const OH_Huks_Result init_result =
      OH_Huks_InitSession(&alias, set.get(), &handle, nullptr);
  if (!Ok(init_result)) {
    LOG(ERROR) << "OHOS HUKS: init session failed, error "
               << init_result.errorCode;
    return {std::nullopt, init_result.errorCode};
  }

  // Room for the ciphertext and, when encrypting, the tag HUKS appends.
  std::vector<uint8_t> output(input.size() + kAeTagBytes + 64);
  OH_Huks_Blob in = ToBlob(input);
  OH_Huks_Blob out{static_cast<uint32_t>(output.size()), output.data()};
  const OH_Huks_Result result =
      OH_Huks_FinishSession(&handle, set.get(), &in, &out);
  if (!Ok(result)) {
    OH_Huks_AbortSession(&handle, set.get());
    LOG(ERROR) << "OHOS HUKS: "
               << (purpose == OH_HUKS_KEY_PURPOSE_ENCRYPT ? "wrapping"
                                                          : "unwrapping")
               << " failed, error " << result.errorCode;
    return {std::nullopt, result.errorCode};
  }
  output.resize(out.size);
  return {std::move(output), OH_HUKS_SUCCESS};
}

bool IsPermanentUnwrapFailure(int32_t code) {
  return code == OH_HUKS_ERR_CODE_CRYPTO_FAIL ||
         code == OH_HUKS_ERR_CODE_ITEM_NOT_EXIST ||
         code == OH_HUKS_ERR_CODE_KEY_AUTH_PERMANENTLY_INVALIDATED;
}

bool WriteKeyToDisk(const base::FilePath& path,
                    base::span<const uint8_t> key) {
  std::vector<uint8_t> nonce(kNonceBytes);
  base::RandBytes(nonce);
  TransformResult wrapped =
      Transform(OH_HUKS_KEY_PURPOSE_ENCRYPT, nonce, key, {});
  if (!wrapped.data || wrapped.data->size() < kAeTagBytes) {
    return false;
  }
  // HUKS appends the tag; split it out so the layout is fixed.
  const size_t cipher_len = wrapped.data->size() - kAeTagBytes;
  std::vector<uint8_t> file;
  file.insert(file.end(), nonce.begin(), nonce.end());
  file.insert(file.end(), wrapped.data->begin() + cipher_len,
              wrapped.data->end());
  file.insert(file.end(), wrapped.data->begin(),
              wrapped.data->begin() + cipher_len);

  return !path.empty() &&
         base::ImportantFileWriter::WriteFileAtomically(
             path, base::as_string_view(base::span(file)));
}

// Reads the key, creating it the first time. Runs off the UI thread: HUKS
// talks to another process and the file is on disk.
std::optional<std::vector<uint8_t>> LoadOrCreateKey() {
  base::ScopedBlockingCall scoped_blocking_call(FROM_HERE,
                                                base::BlockingType::MAY_BLOCK);
  const base::FilePath path = WrappedKeyPath();
  if (path.empty()) {
    return std::nullopt;
  }

  const int32_t exists_rc = CheckHuksKeyExists();
  if (exists_rc != OH_HUKS_SUCCESS &&
      exists_rc != OH_HUKS_ERR_CODE_ITEM_NOT_EXIST) {
    // Transient HUKS failure -- never overwrite the wrapped key file on disk.
    LOG(ERROR) << "OHOS HUKS: wrapping key existence check failed, error "
               << exists_rc;
    return std::nullopt;
  }

  const bool had_file = base::PathExists(path);
  if (exists_rc == OH_HUKS_SUCCESS && had_file) {
    std::string blob;
    if (!base::ReadFileToString(path, &blob)) {
      if (base::PathExists(path)) {
        // File exists but could not be read right now; do not destroy it.
        LOG(ERROR) << "OHOS HUKS: failed to read wrapped key at " << path;
        return std::nullopt;
      }
    } else if (blob.size() < kNonceBytes + kAeTagBytes + kKeyBytes) {
      g_key_was_replaced.store(true, std::memory_order_release);
      LOG(WARNING) << "OHOS HUKS: stored key file is truncated (" << blob.size()
                   << " bytes) -- starting a new one";
    } else {
      const auto bytes = base::as_byte_span(blob);
      TransformResult res =
          Transform(OH_HUKS_KEY_PURPOSE_DECRYPT, bytes.first(kNonceBytes),
                    bytes.subspan(kNonceBytes + kAeTagBytes),
                    bytes.subspan(kNonceBytes, kAeTagBytes));
      if (res.data.has_value()) {
        g_huks_protected.store(true, std::memory_order_release);
        LOG(WARNING) << "OHOS HUKS: opened the wrapped OSCrypt key";
        return res.data;
      }
      if (!IsPermanentUnwrapFailure(res.error_code)) {
        // Transient HUKS error (IPC/service/busy/memory/file). Preserve the
        // existing key file so the next launch can decrypt existing data.
        LOG(ERROR) << "OHOS HUKS: transient unwrap failure, error "
                   << res.error_code << " -- keeping existing key file";
        return std::nullopt;
      }
      // Permanent cryptographic mismatch: the old wrapping key can no longer
      // unwrap this file (new device, restored backup, or reinstall).
      g_key_was_replaced.store(true, std::memory_order_release);
      LOG(WARNING) << "OHOS HUKS: permanent unwrap failure, error "
                   << res.error_code
                   << " -- starting a new key, and anything it protected is "
                      "gone";
    }
  } else if (exists_rc == OH_HUKS_ERR_CODE_ITEM_NOT_EXIST) {
    if (!GenerateHuksKey()) {
      return std::nullopt;
    }
    if (had_file) {
      g_key_was_replaced.store(true, std::memory_order_release);
      LOG(WARNING) << "OHOS HUKS: wrapping key missing on device while wrapped "
                      "file exists -- starting a new one, and anything it "
                      "protected is gone";
    }
  }

  std::vector<uint8_t> key(kKeyBytes);
  base::RandBytes(key);
  if (!WriteKeyToDisk(path, key)) {
    // Better no provider than one whose key is forgotten on restart: OSCrypt
    // would encrypt with it and nothing could read the result again.
    LOG(ERROR) << "OHOS HUKS: could not store the wrapped key at " << path;
    return std::nullopt;
  }
  g_huks_protected.store(true, std::memory_order_release);
  LOG(WARNING) << "OHOS HUKS: created and wrapped a new OSCrypt key";
  return key;
}

class LegacyPosixDecryptKeyProvider : public os_crypt_async::KeyProvider {
 public:
  LegacyPosixDecryptKeyProvider() = default;

 private:
  void GetKey(KeyCallback callback) override {
    std::move(callback).Run(
        kLegacyV10Tag,
        os_crypt_async::Encryptor::Key(
            kLegacyV10Key, os_crypt_async::mojom::Algorithm::kAES128CBC));
  }

  // Decrypt-only: never silently downgrade new writes to the hardcoded key.
  bool UseForEncryption() override { return false; }
};

class HuksKeyProvider : public os_crypt_async::KeyProvider {
 public:
  HuksKeyProvider() = default;

 private:
  void GetKey(KeyCallback callback) override {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce(&LoadOrCreateKey),
        base::BindOnce(
            [](KeyCallback callback,
               std::optional<std::vector<uint8_t>> key) {
              if (!key) {
                // Temporary rather than permanent: HUKS can be unavailable
                // while the device is still starting, and saying permanent
                // invites callers to treat old data as lost.
                std::move(callback).Run(
                    kHuksTag,
                    base::unexpected(KeyError::kTemporarilyUnavailable));
                return;
              }
              std::move(callback).Run(
                  kHuksTag,
                  os_crypt_async::Encryptor::Key(
                      *key, os_crypt_async::mojom::Algorithm::kAES256GCM));
            },
            std::move(callback)));
  }

  bool UseForEncryption() override { return true; }
};

}  // namespace

std::unique_ptr<os_crypt_async::KeyProvider> MakeHuksKeyProvider() {
  return std::make_unique<HuksKeyProvider>();
}

std::unique_ptr<os_crypt_async::KeyProvider>
MakeLegacyPosixDecryptKeyProvider() {
  return std::make_unique<LegacyPosixDecryptKeyProvider>();
}

bool PasswordsAreProtectedByHuks() {
  return g_huks_protected.load(std::memory_order_acquire);
}

bool WrappedKeyWasReplaced() {
  return g_key_was_replaced.load(std::memory_order_acquire);
}

bool ConsumeWrappedKeyWasReplaced() {
  return g_key_was_replaced.exchange(false, std::memory_order_acq_rel);
}

}  // namespace chrome::ohos
