// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/ohos/shell_password_cleanup_ohos.h"

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/supports_user_data.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/password_manager/factories/profile_password_store_factory.h"
#include "chrome/browser/ohos/url_protection/url_protection.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/ohos/huks_key_provider_ohos.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"

namespace chrome::ohos {

namespace {

// Set once the sweep has run. That pref is the whole condition: what is being
// cleared is whatever the shared key wrote, and the first start of a build
// carrying this code is exactly the moment to do it.
//
// Not conditioned on whether HUKS is now providing the key -- it is, in the
// same build -- because that would mean the sweep never ran and the old
// credentials stayed, readable by the key every Chromium build shares.
constexpr char kSweptPref[] = "ohos.passwords_saved_without_protection_cleared";
constexpr char kCleanupScheduledKey[] = "ohos.password_cleanup_scheduled";

struct CleanupMarker : public base::SupportsUserData::Data {};

void RunPasswordCleanupAfterOsCryptReady(
    base::WeakPtr<Profile> weak_profile,
    scoped_refptr<os_crypt_async::Encryptor>) {
  Profile* profile = weak_profile.get();
  if (!profile || profile->IsOffTheRecord()) {
    return;
  }
  PrefService* prefs = profile->GetPrefs();
  if (!prefs) {
    return;
  }

  // Consume only after OSCryptAsync has finished running HuksKeyProvider so
  // this cannot race with LoadOrCreateKey() on the ThreadPool.
  const bool replaced = ConsumeWrappedKeyWasReplaced();
  if (prefs->GetBoolean(kSweptPref) && !replaced) {
    return;
  }
  if (!PasswordsAreProtectedByHuks() && !replaced) {
    // HUKS experienced a transient failure; keep existing credentials intact.
    LOG(WARNING) << "OHOS passwords: skipping cleanup while HUKS key is "
                    "temporarily unavailable";
    return;
  }

  scoped_refptr<password_manager::PasswordStoreInterface> store =
      ProfilePasswordStoreFactory::GetForProfile(
          profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!store) {
    // Retry on a subsequent call if the password store is not up yet.
    profile->RemoveUserData(&kCleanupScheduledKey);
    return;
  }

  // Everything, not a window: the whole file was written with the lost/shared
  // key.
  store->RemoveLoginsCreatedBetween(
      FROM_HERE, base::Time(), base::Time::Max(),
      base::BindOnce(
          [](bool replaced_key, bool success) {
            LOG(WARNING) << "OHOS passwords: cleared stored credentials -- "
                         << (replaced_key
                                 ? "the key that protected them is gone "
                                   "(new device, restore or reinstall)"
                                 : "they predate any real protection")
                         << ", success=" << success;
          },
          replaced));
  prefs->SetBoolean(kSweptPref, true);
}

}  // namespace

void RegisterPasswordCleanupPrefs(PrefRegistrySimple* registry) {
  url_protection::RegisterPrefs(registry);
  registry->RegisterBooleanPref(kSweptPref, false);
  // No longer read: filling always asks (ohos-password-fill-always-auth.patch).
  // Still registered so profiles that stored a value keep loading cleanly.
  registry->RegisterBooleanPref("ohos.password_fill_requires_auth", true);
  // Off by default: HarmonyOS's Password Vault fills and saves instead of
  // Chromium only when the user turns it on (password_vault_ohos.h).
  registry->RegisterBooleanPref("ohos.password_vault_enabled", false);
  // Set once the user has verified themselves to turn on password sync,
  // cleared when they turn it off or sign out (shell_password_sync_ohos.cc).
  registry->RegisterBooleanPref("ohos.password_sync_authorized", false);
}

void ClearPasswordsSavedWithoutProtection(Profile* profile) {
  if (!profile || profile->IsOffTheRecord()) {
    return;
  }
  if (!g_browser_process || !g_browser_process->os_crypt_async()) {
    return;
  }
  if (profile->GetUserData(&kCleanupScheduledKey)) {
    return;
  }
  profile->SetUserData(&kCleanupScheduledKey, std::make_unique<CleanupMarker>());
  g_browser_process->os_crypt_async()->GetInstance(base::BindOnce(
      &RunPasswordCleanupAfterOsCryptReady, profile->GetWeakPtr()));
}

}  // namespace chrome::ohos
