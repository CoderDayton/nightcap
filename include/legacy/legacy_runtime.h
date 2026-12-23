#ifndef MOCKTAIL_LEGACY_LEGACY_RUNTIME_H_
#define MOCKTAIL_LEGACY_LEGACY_RUNTIME_H_

#include <memory>
#include <optional>
#include <utility>

#include "mocktail/status.h"
#include "runtime/auth_runtime_composition.h"
#include "runtime/command_line.h"
#include "runtime/live_config.h"
#include "runtime/memory_limit.h"
#include "runtime/roblox_cookie_jar.h"
#include "runtime/server_info.h"
#include "services/client_settings_service.h"

namespace jnivm {
class VM;
}  // namespace jnivm

namespace mocktail::legacy {

class RuntimeDependencies final {
 public:
  using ShutdownBeforePlatformCallback = Status (*)(jnivm::VM* vm);

  RuntimeDependencies() = default;
  explicit RuntimeDependencies(
      runtime::AuthRuntimeComposition composition,
      ShutdownBeforePlatformCallback shutdown_before_platform = nullptr)
      : jni_vm_(std::move(composition.jni_vm)),
        account_identity_(std::move(composition.account_identity)),
        roblox_credential_(std::move(composition.credential)),
        startup_cookies_(runtime::CombineRobloxStartupCookies(
            roblox_credential_.view(), composition.saved_cookies.view(),
            composition.browser_tracker)),
        clear_persisted_web_view_cookie_(
            composition.rejected_credential_retired ||
            composition.clear_web_view_cookie),
        shutdown_before_platform_(shutdown_before_platform) {}
  ~RuntimeDependencies() {
    if (jni_vm_ != nullptr && shutdown_before_platform_ != nullptr) {
      (void)shutdown_before_platform_(jni_vm_.get());
    }
  }

  RuntimeDependencies(const RuntimeDependencies&) = delete;
  RuntimeDependencies& operator=(const RuntimeDependencies&) = delete;
  RuntimeDependencies(RuntimeDependencies&& other) noexcept
      : jni_vm_(std::move(other.jni_vm_)),
        account_identity_(std::move(other.account_identity_)),
        roblox_credential_(std::move(other.roblox_credential_)),
        startup_cookies_(std::move(other.startup_cookies_)),
        clear_persisted_web_view_cookie_(std::exchange(
            other.clear_persisted_web_view_cookie_, false)),
        shutdown_before_platform_(
            std::exchange(other.shutdown_before_platform_, nullptr)),
        overlay_baseline_(other.overlay_baseline_),
        live_config_(std::move(other.live_config_)),
        memory_watchdog_(std::exchange(other.memory_watchdog_, nullptr)),
        client_settings_(std::move(other.client_settings_)) {}
  RuntimeDependencies& operator=(RuntimeDependencies&& other) noexcept {
    if (this == &other) {
      return *this;
    }
    if (jni_vm_ != nullptr && shutdown_before_platform_ != nullptr) {
      (void)shutdown_before_platform_(jni_vm_.get());
    }
    jni_vm_ = std::move(other.jni_vm_);
    account_identity_ = std::move(other.account_identity_);
    roblox_credential_ = std::move(other.roblox_credential_);
    startup_cookies_ = std::move(other.startup_cookies_);
    clear_persisted_web_view_cookie_ =
        std::exchange(other.clear_persisted_web_view_cookie_, false);
    shutdown_before_platform_ =
        std::exchange(other.shutdown_before_platform_, nullptr);
    overlay_baseline_ = other.overlay_baseline_;
    live_config_ = std::move(other.live_config_);
    memory_watchdog_ = std::exchange(other.memory_watchdog_, nullptr);
    client_settings_ = std::move(other.client_settings_);
    return *this;
  }

  const std::shared_ptr<jnivm::VM>& jni_vm() const { return jni_vm_; }
  const jnivm::RobloxAuthIdentity& account_identity() const {
    return account_identity_;
  }
  const runtime::SecureRobloxCredential& roblox_credential() const {
    return roblox_credential_;
  }
  // Credential plus saved roblox.com cookies, for nativeSetMultipleCookies.
  const runtime::SecureRobloxCredential& startup_cookies() const {
    return startup_cookies_;
  }
  bool clear_persisted_web_view_cookie() const {
    return clear_persisted_web_view_cookie_;
  }

  // config.yaml as the launch settings were read from it.
  const std::optional<runtime::OverlayConfigReloader::Baseline>&
  overlay_baseline() const {
    return overlay_baseline_;
  }
  void set_overlay_baseline(
      const runtime::OverlayConfigReloader::Baseline& baseline) {
    overlay_baseline_ = baseline;
  }

  runtime::LiveConfigReloader* live_config() const {
    return live_config_.get();
  }
  runtime::MemoryLimitWatchdog* memory_watchdog() const {
    return memory_watchdog_;
  }
  void set_live_config(std::unique_ptr<runtime::LiveConfigReloader> reloader,
                       runtime::MemoryLimitWatchdog* watchdog) {
    live_config_ = std::move(reloader);
    memory_watchdog_ = watchdog;
  }

  // Roblox's flags when startup already resolved them, else empty.
  const std::optional<services::ClientSettingsResult>& client_settings() const {
    return client_settings_;
  }
  void set_client_settings(services::ClientSettingsResult settings) {
    client_settings_ = std::move(settings);
  }

  // Transitional teardown boundary. Runtime-owned subsystems release
  // SDL resources here after guest workers stop and before window shutdown.
  Status ShutdownBeforePlatform() {
    return shutdown_before_platform_ == nullptr
               ? Status::Ok()
               : shutdown_before_platform_(jni_vm_.get());
  }

 private:
  std::shared_ptr<jnivm::VM> jni_vm_;
  jnivm::RobloxAuthIdentity account_identity_;
  runtime::SecureRobloxCredential roblox_credential_;
  runtime::SecureRobloxCredential startup_cookies_;
  bool clear_persisted_web_view_cookie_ = false;
  ShutdownBeforePlatformCallback shutdown_before_platform_ = nullptr;
  std::optional<runtime::OverlayConfigReloader::Baseline> overlay_baseline_;
  std::unique_ptr<runtime::LiveConfigReloader> live_config_;
  runtime::MemoryLimitWatchdog* memory_watchdog_ = nullptr;
  std::optional<services::ClientSettingsResult> client_settings_;
};

// Transitional runtime kept for the reverse-engineered startup path.
int Run(const runtime::CommandLineOptions& options,
        RuntimeDependencies dependencies);

}  // namespace mocktail::legacy

#endif  // MOCKTAIL_LEGACY_LEGACY_RUNTIME_H_
