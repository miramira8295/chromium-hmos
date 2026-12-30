// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license.
#include "chrome/browser/ui/ohos/shell_proxy_vault_ohos.h"
#include <asset/asset_api.h>
#include <openssl/crypto.h>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include "base/json/json_reader.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "base/values.h"
namespace chrome::ohos {
namespace {
constexpr char kPrefix[] = "lumie.proxy.v1.";
constexpr char kV2Magic[3] = {'v', '2', '\0'};
constexpr size_t kMaxAssetSecretBytes = 1024;
Asset_Attr BlobAttr(uint32_t tag, const std::string& text) {
  Asset_Attr attr{};
  attr.tag = tag;
  attr.value.blob.size = static_cast<uint32_t>(text.size());
  attr.value.blob.data = reinterpret_cast<uint8_t*>(const_cast<char*>(text.data()));
  return attr;
}
Asset_Attr NumberAttr(uint32_t tag, uint32_t number) {
  Asset_Attr attr{};
  attr.tag = tag;
  attr.value.u32 = number;
  return attr;
}
bool ValidRef(const std::string& ref) {
  return base::StartsWith(ref, kPrefix) &&
         base::Uuid::ParseLowercase(ref.substr(sizeof(kPrefix) - 1)).is_valid();
}
void AppendU16BE(std::string* out, uint16_t value) {
  out->push_back(static_cast<char>((value >> 8) & 0xff));
  out->push_back(static_cast<char>(value & 0xff));
}
uint16_t ReadU16BE(const uint8_t* ptr) {
  return static_cast<uint16_t>((static_cast<uint16_t>(ptr[0]) << 8) |
                               static_cast<uint16_t>(ptr[1]));
}
std::optional<ShellProxySecret> DecodeV2(const uint8_t* data, size_t size) {
  if (size < sizeof(kV2Magic) + 4) return std::nullopt;
  if (data[0] != 'v' || data[1] != '2' || data[2] != '\0') return std::nullopt;
  const size_t ulen = ReadU16BE(data + 3);
  if (sizeof(kV2Magic) + 2 + ulen + 2 > size) return std::nullopt;
  const size_t plen = ReadU16BE(data + 5 + ulen);
  if (sizeof(kV2Magic) + 4 + ulen + plen != size) return std::nullopt;
  ShellProxySecret secret;
  secret.username.assign(reinterpret_cast<const char*>(data + 5), ulen);
  secret.password.assign(reinterpret_cast<const char*>(data + 7 + ulen), plen);
  return secret;
}
}
std::optional<std::string> StoreShellProxySecret(const ShellProxySecret& secret) {
  if (secret.username.size() > 255 || secret.password.size() > 255) {
    return std::nullopt;
  }
  // Compact binary v2 layout: "v2\0" + u16be(user_len) + user + u16be(pass_len) + pass.
  // Max size is 3 + 2 + 255 + 2 + 255 = 517 bytes, always well below OHOS Asset's 1024B limit.
  std::string bytes;
  bytes.reserve(sizeof(kV2Magic) + 4 + secret.username.size() + secret.password.size());
  bytes.append(kV2Magic, sizeof(kV2Magic));
  AppendU16BE(&bytes, static_cast<uint16_t>(secret.username.size()));
  bytes.append(secret.username);
  AppendU16BE(&bytes, static_cast<uint16_t>(secret.password.size()));
  bytes.append(secret.password);
  if (bytes.size() > kMaxAssetSecretBytes) {
    OPENSSL_cleanse(bytes.data(), bytes.size());
    return std::nullopt;
  }
  const std::string ref = std::string(kPrefix) + base::Uuid::GenerateRandomV4().AsLowercaseString();
  Asset_Attr attrs[] = {
      BlobAttr(ASSET_TAG_ALIAS, ref), BlobAttr(ASSET_TAG_SECRET, bytes),
      NumberAttr(ASSET_TAG_ACCESSIBILITY, ASSET_ACCESSIBILITY_DEVICE_UNLOCKED),
      NumberAttr(ASSET_TAG_SYNC_TYPE, ASSET_SYNC_TYPE_NEVER),
      NumberAttr(ASSET_TAG_CONFLICT_RESOLUTION, ASSET_CONFLICT_THROW_ERROR)};
  const int result = OH_Asset_Add(attrs, std::size(attrs));
  OPENSSL_cleanse(bytes.data(), bytes.size());
  return result == ASSET_SUCCESS ? std::optional(ref) : std::nullopt;
}
std::optional<ShellProxySecret> LoadShellProxySecret(const std::string& ref) {
  if (!ValidRef(ref)) return std::nullopt;
  Asset_Attr query[] = {BlobAttr(ASSET_TAG_ALIAS, ref), NumberAttr(ASSET_TAG_RETURN_TYPE, ASSET_RETURN_ALL)};
  Asset_ResultSet results{};
  if (OH_Asset_Query(query, std::size(query), &results) != ASSET_SUCCESS) return std::nullopt;
  std::optional<ShellProxySecret> secret;
  if (results.count == 1) {
    const auto& result = results.results[0];
    for (uint32_t i = 0; i < result.count; ++i) {
      auto& attr = result.attrs[i];
      if (attr.tag != ASSET_TAG_SECRET) continue;
      const auto& blob = attr.value.blob;
      if (blob.size >= sizeof(kV2Magic) && blob.data[0] == 'v' &&
          blob.data[1] == '2' && blob.data[2] == '\0') {
        secret = DecodeV2(blob.data, blob.size);
      } else if (blob.size > 0 && blob.data[0] == '{') {
        const auto dict = base::JSONReader::ReadDict(
            std::string_view(reinterpret_cast<const char*>(blob.data), blob.size),
            base::JSON_PARSE_RFC);
        if (dict && dict->FindString("username") && dict->FindString("password")) {
          secret = ShellProxySecret{*dict->FindString("username"), *dict->FindString("password")};
        }
      }
      if (blob.data && blob.size > 0) {
        OPENSSL_cleanse(blob.data, blob.size);
      }
    }
  }
  OH_Asset_FreeResultSet(&results);
  return secret;
}
void RemoveShellProxySecret(const std::string& ref) {
  if (!ValidRef(ref)) return;
  auto query = BlobAttr(ASSET_TAG_ALIAS, ref);
  OH_Asset_Remove(&query, 1);
}
}
