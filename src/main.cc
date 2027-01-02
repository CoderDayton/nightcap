// Modified by vii from komaruworld/mocktail. See README "About this fork".
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "compat/crash_reporter.h"
#include "compat/bionic_local_proxy.h"
#include "compat/elf_build_id.h"
#include "compat/file_digest_record.h"
#include "compat/host_abi_profile.h"
#include "compat/payload_compatibility.h"
#include "legacy/legacy_runtime.h"
#include "libc_shim/libc_shim.h"
#include "mocktail/audio/fmod_jni_audio_bridge.h"
#include "mocktail/audio/webrtc_jni_audio_bridge.h"
#include "mocktail/audio/roblox_output_device_bridge.h"
#include "mocktail/vr/headset_detection.h"
#include "mocktail/vr/openxr_backend.h"
#include "mocktail/vr/openxr_probe.h"
#include "mocktail/vr/roblox_vr_device_bridge.h"
#include "mocktail/vr/virtual_keyboard.h"
#include "runtime/appimage_menu_entry.h"
#include "runtime/asset_overlay_names.h"
#include "runtime/auth_runtime_composition.h"
#include "runtime/command_line.h"
#include "runtime/crash_report_policy.h"
#include "runtime/environment.h"
#include "runtime/external_launch_broker.h"
#include "runtime/failure_dialog.h"
#include "runtime/ca_bundle_client_settings.h"
#include "runtime/game_mode.h"
#include "runtime/graphics_launch_policy.h"
#include "runtime/launch_options.h"
#include "runtime/launcher.h"
#include "runtime/memory_limit.h"
#include "runtime/owned_pthread.h"
#include "runtime/payload_update_preflight.h"
#include "update/roblox_update_offer.h"
#include "runtime/performance_policy.h"
#include "runtime/platform_cache_migration.h"
#include "runtime/process_diagnostics.h"
#include "runtime/process_launch_policy.h"
#include "runtime/roblox_app_storage.h"
#include "runtime/roblox_cookie_store.h"
#include "runtime/roblox_desktop_app_policy.h"
#include "runtime/roblox_experience_launch_bridge.h"
#include "runtime/roblox_fullscreen_runtime_bridge.h"
#include "runtime/roblox_launch_uri.h"
#include "runtime/roblox_text_display_state.h"
#include "runtime/roblox_text_editor.h"
#include "runtime/runtime_config_bootstrap.h"
#include "runtime/runtime_config_file.h"
#include "runtime/runtime_paths.h"
#include "runtime/session_log.h"
#include "runtime/running_instance.h"
#include "runtime/server_info_overlay.h"
#include "runtime/settings_launcher.h"
#include "runtime/roblox_cache.h"
#include "runtime/android_device_id.h"
#include "runtime/launch_program.h"
#include "runtime/linuxulator_alsa.h"
#include "runtime/linuxulator_home.h"
#include "runtime/single_instance_lock.h"
#include "runtime/support_bundle.h"
#include "runtime/supported_launch_policy.h"
#include "runtime/system_proxy.h"
#include "runtime/webview_helper_launcher.h"
#include "services/auth_service.h"
#include "services/browser_tracker_service.h"
#include "services/client_settings_service.h"
#include "services/http_client.h"
#include "window/window.h"
#include "plugins/launch_layers.h"

namespace {

constexpr char kOtaRestartedVariable[] = "MOCKTAIL_OTA_RESTARTED";

struct AndroidWindowBridgeContext {};

class ExternalLaunchBrokerScope final {
 public:
  ~ExternalLaunchBrokerScope() { (void)Shutdown(); }

  std::shared_ptr<mocktail::runtime::ExternalLaunchBroker>& broker() {
    return broker_;
  }

  mocktail::Status Shutdown() {
    if (broker_ == nullptr) {
      return mocktail::Status::Ok();
    }
    mocktail::runtime::ClearActiveExternalLaunchBroker(broker_.get());
    mocktail::Status status = broker_->Shutdown();
    broker_.reset();
    return status;
  }

 private:
  std::shared_ptr<mocktail::runtime::ExternalLaunchBroker> broker_;
};

void SecureErase(char* data, std::size_t size) {
  volatile char* bytes = data;
  for (std::size_t index = 0; bytes != nullptr && index < size; ++index) {
    bytes[index] = '\0';
  }
}

bool QueueAndroidWindowFlags(void*, int flags, int mask) {
  return mocktail::window::RequestFullscreenFromAndroidWindowFlags(flags, mask);
}

mocktail::Status ShutdownPlatformBridges(jnivm::VM* vm) {
  if (vm == nullptr) {
    return mocktail::Status::Error(mocktail::StatusCode::kInvalidArgument,
                                   "platform bridge shutdown requires a VM");
  }
  vm->ClearAndroidWindowCallbacks();
  const mocktail::Status voice_status =
      mocktail::audio::ShutdownWebRtcJniAudioBridge(vm);
  const mocktail::Status playback_status =
      mocktail::audio::ShutdownFmodJniAudioBridge(vm);
  return !voice_status.ok() ? voice_status : playback_status;
}

std::filesystem::path OtaPatchBackupDirectory(
    const std::filesystem::path& app_storage_file) {
  return app_storage_file.parent_path().parent_path() / "OTAPatchBackups";
}

class OtaPatchRestartWatch final {
 public:
  ~OtaPatchRestartWatch() { Stop(); }

  // `no_restart` runs on the watch's thread when it ends without asking for
  // the restart.
  void Start(std::filesystem::path app_storage_file,
             std::vector<mocktail::runtime::OtaPatchSeed> patches,
             std::function<void()> no_restart) {
    thread_ = std::thread([this, app_storage_file = std::move(app_storage_file),
                           patches = std::move(patches),
                           no_restart = std::move(no_restart)] {
      const std::filesystem::path backups =
          OtaPatchBackupDirectory(app_storage_file);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while (!stop_ && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (mocktail::runtime::CountUnrecordedOtaPatches(
                app_storage_file, backups, patches) == 0) {
          continue;
        }
        const auto settle =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stop_ && std::chrono::steady_clock::now() < settle) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (stop_) {
          break;
        }
        restart_requested_ = true;
        std::cout << "  [runtime] restarting once to load the Roblox UI "
                     "downloaded on first launch\n"
                  << std::flush;
        kill(getpid(), SIGTERM);
        return;
      }
      no_restart();
    });
  }

  void Stop() {
    stop_ = true;
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  bool restart_requested() const { return restart_requested_; }

 private:
  std::atomic<bool> stop_{false};
  std::atomic<bool> restart_requested_{false};
  std::thread thread_;
};

constexpr char kSignedOutRestartVariable[] = "MOCKTAIL_SIGNED_OUT_RESTART";
std::atomic<bool> g_account_switch_pending{false};
std::atomic<bool> g_account_switch_restart{false};
std::atomic<bool> g_signed_out_restart{false};
std::filesystem::path g_account_cookie_file;
std::filesystem::path g_app_storage_file;

void RequestAccountSwitchRestart(void* vm, bool signed_in) {
  if (g_account_switch_pending.exchange(true)) {
    return;
  }
  if (signed_in) {
    const auto since =
        std::filesystem::file_time_type::clock::now() - std::chrono::seconds(2);
    const bool started = mocktail::runtime::StartDetachedThread(
        [app_storage = g_app_storage_file, since] {
      const mocktail::runtime::SavedAccountBlob result =
          mocktail::runtime::WaitForSavedRobloxAccountBlob(
              app_storage, since, std::chrono::seconds(5));
      std::cout << "  [auth] account switched; account blob "
                << (result.saved ? "saved" : "not saved")
                << " length=" << result.blob.size()
                << "; restarting signed in as the new account\n"
                << std::flush;
      g_account_switch_restart = true;
      kill(getpid(), SIGTERM);
    });
    if (!started) {
      std::cout << "  [auth] account switched; restarting without waiting "
                   "for the account blob\n"
                << std::flush;
      g_account_switch_restart = true;
      kill(getpid(), SIGTERM);
    }
    return;
  }
  g_account_switch_restart = true;
  g_signed_out_restart = true;
  // Stops new saves and finishes a queued one first, so it cannot write the
  // sign-in back after it is removed below.
  if (vm != nullptr) static_cast<jnivm::VM*>(vm)->ClearRobloxCredentialSink();
  std::error_code error;
  std::filesystem::remove(g_account_cookie_file, error);
  if (error) {
    std::cerr << "  [auth] signed out, but the saved sign-in could not be "
                 "removed: "
              << error.message() << '\n';
  }
  // With auth.use_libsecret the sign-in lives in the keyring, not the file.
  const auto secrets = mocktail::runtime::OpenRobloxSecretStore();
  if (secrets->enabled()) {
    (void)secrets->Clear(g_account_cookie_file);
    mocktail::runtime::StoredCookie left = secrets->Load(g_account_cookie_file);
    if (left.status == mocktail::runtime::StoredCookieStatus::kFound) {
      std::cerr << "  [auth] signed out, but the keyring sign-in could not be "
                   "removed\n";
    }
    SecureErase(left.value.data(), left.value.size());
  }
  std::cout << "  [auth] signed out; restarting at the Roblox sign-in "
               "screen\n";
  std::cout << std::flush;
  kill(getpid(), SIGTERM);
}


void LogStartupStep(const char* step,
                    std::chrono::steady_clock::time_point started) {
  std::cout << "  [startup] " << step << " ms="
            << std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - started)
                   .count()
            << '\n';
}

// A link the launcher started this run with. The argv copy is zeroed after
// parsing, so restarts before the join add it back from here.
std::string g_launcher_link;

void AddLauncherLink(mocktail::runtime::LaunchCommand* command) {
  if (!g_launcher_link.empty()) command->arguments.push_back(g_launcher_link);
}

// A private server's link holds its code, so it is kept only while a restart
// could still need it.
void ForgetLauncherLink() {
  SecureErase(g_launcher_link.data(), g_launcher_link.size());
  g_launcher_link.clear();
}

void RestartNightcap(bool after_ota_patches) {
  std::optional<mocktail::runtime::LaunchCommand> command =
      mocktail::runtime::ReadLaunchCommand(getpid());
  if (!command.has_value() || command->environment.empty()) {
    std::cerr << "  [runtime] cannot read this launch, so no restart\n";
    return;
  }
  if (after_ota_patches) {
    command->environment.push_back(std::string(kOtaRestartedVariable) +
                                   "=1");
    AddLauncherLink(&*command);
  }
  std::vector<std::string>& environment = command->environment;
  const std::string signed_out_prefix =
      std::string(kSignedOutRestartVariable) + "=";
  environment.erase(
      std::remove_if(environment.begin(), environment.end(),
                     [&](const std::string& variable) {
                       return variable.rfind(signed_out_prefix, 0) == 0;
                     }),
      environment.end());
  if (g_account_switch_restart) {
    // Also from what a later restart or Play restores.
    nightcap::launch::ForgetVariable(&environment, "MOCKTAIL_ROBLOX_COOKIES");
    nightcap::launch::ForgetVariable(&environment, "MOCKTAIL_COOKIE_FILE");
  }
  if (g_signed_out_restart) {
    environment.push_back(signed_out_prefix + "1");
  }
  nightcap::launcher::AddSkipLauncher(&environment, nullptr);
  std::cout.flush();
  std::cerr.flush();
  std::string error;
  if (!mocktail::runtime::ReplaceProcess("/proc/self/exe", *command, &error)) {
    std::cerr << "  [runtime] restart failed: " << error << '\n';
  }
}

// Must run before the join link is zeroed and before Roblox loads.
void RestartWithLocalProxy() {
  const mocktail::runtime::ProcessEnvironment environment;
  const mocktail::runtime::RuntimeConfigLoadResult saved =
      mocktail::runtime::LoadRuntimeConfig(
          environment,
          mocktail::runtime::RuntimePaths::FromEnvironment(environment)
              .config_file());
  if (!saved || saved.config.use_system_proxy()) return;
  std::optional<mocktail::runtime::LaunchCommand> command =
      mocktail::runtime::ReadLaunchCommand(getpid());
  if (!command.has_value() || command->environment.empty() ||
      !mocktail::runtime::AddLocalProxy(saved.config.network_proxy(),
                                        &command->environment)) {
    return;
  }
  nightcap::launcher::AddSkipLauncher(&command->environment, nullptr);
  std::cout.flush();
  std::cerr.flush();
  std::string error;
  if (!mocktail::runtime::ReplaceProcess("/proc/self/exe", *command, &error)) {
    std::cerr << "  [network] cannot start again with the proxy: " << error
              << '\n';
  }
}

void PromptFirstLaunchSignIn(
    const mocktail::runtime::ProcessEnvironment& environment,
    const mocktail::runtime::RuntimePaths& paths,
    mocktail::services::AuthService& auth_service,
    const std::shared_ptr<mocktail::services::HttpClient>& http_client,
    mocktail::runtime::AuthRuntimeComposition* composition) {
  if (composition == nullptr ||
      composition->status != mocktail::runtime::AuthRuntimeStatus::kGuest ||
      environment.Get("MOCKTAIL_GUEST") == "1" ||
      environment.Get("MOCKTAIL_SKIP_FIRST_LAUNCH_LOGIN") == "1") {
    return;
  }
  if (environment.Get("MOCKTAIL_NATIVE_LOGIN") != "0") {
    std::cout << "  [auth] native sign-in selected; opening Roblox welcome screen\n";
    return;
  }

  std::filesystem::path helper;
  const char* helper_override = std::getenv("MOCKTAIL_WEBVIEW_HELPER");
  if (helper_override != nullptr && helper_override[0] != '\0') {
    helper = helper_override;
  } else {
    std::error_code error;
    const std::filesystem::path executable =
        std::filesystem::read_symlink("/proc/self/exe", error);
    if (!error && !executable.empty()) {
      helper = executable.parent_path() / "mocktail_webview_helper";
    }
  }
  std::error_code exists_error;
  if (helper.empty() || !std::filesystem::exists(helper, exists_error)) {
    return;
  }

  std::cout << "\n======================================================\n"
            << "  First-Time Setup: Roblox Sign-In\n"
            << "======================================================\n"
            << "  [auth] no saved session found; opening desktop sign-in window...\n"
            << "  [auth] tip: you can use Quick Log In (QR code) or username/password\n"
            << "  [auth] (close the sign-in window to play as guest)\n\n";

  struct FirstLaunchContext {
    std::mutex mutex;
    std::string captured_cookie;
    bool finished = false;
  };
  auto context = std::make_shared<FirstLaunchContext>();

  mocktail::runtime::WebViewHelperExitObserver exit_observer;
  exit_observer.context = context;
  exit_observer.on_exit = [](void* ctx) {
    auto* c = static_cast<FirstLaunchContext*>(ctx);
    std::lock_guard<std::mutex> lock(c->mutex);
    c->finished = true;
  };

  const auto launched = mocktail::runtime::LaunchWebViewHelper(
      helper, "https://www.roblox.com/login", exit_observer);
  if (!launched || launched.process == nullptr) {
    return;
  }
  if (!launched.process->WaitUntilReady(std::chrono::milliseconds(5000))) {
    (void)launched.process->RequestClose();
    return;
  }
  (void)launched.process->SetRobloxCookie("");
  (void)launched.process->SetTitle("Roblox sign in");
  (void)launched.process->SetVisible(true);

  std::vector<mocktail::runtime::WebViewHelperEvent> events;
  while (true) {
    {
      std::lock_guard<std::mutex> lock(context->mutex);
      if (context->finished) {
        break;
      }
    }
    if (launched.process->DrainEvents(&events)) {
      for (const auto& event : events) {
        if (event.type ==
            mocktail::runtime::WebViewHelperEventType::kRobloxCookie) {
          std::lock_guard<std::mutex> lock(context->mutex);
          context->captured_cookie = event.payload;
          (void)launched.process->RequestClose();
          break;
        }
      }
      events.clear();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
  }

  if (!context->captured_cookie.empty()) {
    if (mocktail::runtime::PersistRobloxCookie(paths.cookie_file(),
                                               context->captured_cookie)) {
      mocktail::runtime::AuthRuntimeComposition new_comp =
          mocktail::runtime::ComposeAuthRuntime(environment, paths,
                                                auth_service, http_client);
      if (new_comp.status ==
          mocktail::runtime::AuthRuntimeStatus::kAuthenticated) {
        *composition = std::move(new_comp);
        std::cout << "  [auth] desktop sign-in successful; launching authenticated session\n";
      }
    }
  } else {
    std::cout << "  [auth] desktop sign-in window closed; continuing as guest\n";
  }
}

void ConfigureHostDriverEnvironment() {
  auto set_if_unset = [](const char* name, const char* value) {
    if (std::getenv(name) == nullptr) {
      setenv(name, value, 1);
    }
  };
  // Bypass X11 compositor redirection to eliminate presentation latency on X11/XWayland.
  set_if_unset("SDL_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR",
               mocktail::runtime::X11CompositorBypassDefault(
                   mocktail::runtime::ReadProcVersion()));
  // Allow Adaptive Sync / Variable Refresh Rate (G-Sync/FreeSync) where supported.
  set_if_unset("__GL_VRR_ALLOWED", "1");
  // Expand shader disk cache to 2GB so compiled Vulkan/GL shaders are preserved across runs.
  set_if_unset("__GL_SHADER_DISK_CACHE", "1");
  set_if_unset("__GL_SHADER_DISK_CACHE_SIZE", "2147483648");
  // Avoid busy-spin vblank waits on NVIDIA Linux driver.
  set_if_unset("__GL_YIELD", "USLEEP");
  set_if_unset("__GL_THREADED_OPTIMIZATIONS", "1");
}

void ConfigureLinuxulatorAudio(const mocktail::runtime::RuntimePaths& paths) {
  using mocktail::runtime::LinuxulatorAlsaPlan;
  switch (mocktail::runtime::PlanLinuxulatorAlsa(
      mocktail::runtime::ReadLinuxulatorAlsaHost())) {
    case LinuxulatorAlsaPlan::kLeaveAlone:
      return;
    case LinuxulatorAlsaPlan::kOssPluginMissing:
      std::cerr << "  [audio] FreeBSD Linuxulator: no ALSA OSS plugin; install "
                   "alsa-plugins-oss in the Linux userspace for sound\n";
      return;
    case LinuxulatorAlsaPlan::kRouteToOss:
      break;
  }
  std::string error;
  const std::optional<std::filesystem::path> config =
      mocktail::runtime::WriteLinuxulatorOssAlsaConfig(paths.cache_root(),
                                                       &error);
  if (!config.has_value() ||
      setenv("ALSA_CONFIG_PATH", config->c_str(), 1) != 0) {
    std::cerr << "  [audio] FreeBSD Linuxulator: cannot route ALSA to OSS: "
              << (error.empty() ? std::strerror(errno) : error) << '\n';
    return;
  }
  std::cout << "  [audio] FreeBSD Linuxulator: ALSA plays through /dev/dsp "
               "using "
            << config->string() << '\n';
}

void WarnAboutLinuxulatorShadowHome(
    const mocktail::runtime::Environment& environment) {
  const mocktail::runtime::LinuxulatorHomeHost host =
      mocktail::runtime::ReadLinuxulatorHomeHost();
  const std::optional<std::string> shadow =
      mocktail::runtime::FindLinuxulatorShadowHome(host);
  if (!shadow.has_value()) {
    return;
  }
  const std::string message =
      mocktail::runtime::LinuxulatorShadowHomeWarning(host.home, *shadow);
  std::cerr << "  [runtime] WARNING: " << message << '\n';
  (void)mocktail::runtime::ShowWarningDialog(environment, message,
                                             "Home folder is split");
}

void UpdateAppImageMenu(const mocktail::runtime::Environment& environment,
                        const mocktail::runtime::RuntimePaths& paths) {
  using mocktail::runtime::AppImageMenuAction;
  const mocktail::runtime::AppImageMenuOutcome outcome =
      mocktail::runtime::UpdateAppImageMenuEntry(
          mocktail::runtime::AppImageMenuPathsFor(environment, paths),
          mocktail::runtime::RunningAppImage(environment),
          mocktail::runtime::AppImageIcon(environment), [&environment] {
            return mocktail::runtime::AskYesNo(
                environment, "Add Nightcap to the app menu?",
                "Nightcap will show in your app menu and can open Roblox "
                "links. If you delete this AppImage, the entry goes away.",
                "No Thanks", "Add");
          });
  switch (outcome.action) {
    case AppImageMenuAction::kAdded:
      std::cout << "  [appimage] added to the app menu: " << outcome.detail
                << '\n';
      break;
    case AppImageMenuAction::kMoved:
      std::cout << "  [appimage] app menu entry now opens this AppImage: "
                << outcome.detail << '\n';
      break;
    case AppImageMenuAction::kRemoved:
      std::cout << "  [appimage] removed the app menu entry of a deleted "
                   "AppImage: "
                << outcome.detail << '\n';
      break;
    case AppImageMenuAction::kDeclined:
      std::cout << "  [appimage] app menu entry declined, not asking again\n";
      break;
    case AppImageMenuAction::kFailed:
      std::cerr << "  [appimage] cannot update the app menu entry: "
                << outcome.detail << '\n';
      break;
    case AppImageMenuAction::kNone:
      break;
  }
}

enum class NightcapGate { kPlay, kExit, kFailed };

mocktail::compat::BuildIdResult RuntimeBuildId(
    const mocktail::runtime::Environment& environment) {
  // The updater records rejections against this binary; under the AppImage's
  // sharun loader /proc/self/exe is the ELF interpreter instead.
  const auto runtime_binary = environment.Get("MOCKTAIL_UPDATE_RUNTIME_BINARY");
  return mocktail::compat::ReadElfBuildId(
      runtime_binary && !runtime_binary->empty() ? *runtime_binary
                                                 : "/proc/self/exe");
}

// Only a newer build waiting costs a question to Roblox (3.5 s at most).
bool InstalledRobloxIsRefused(const mocktail::runtime::Environment& environment,
                              const mocktail::runtime::RuntimePaths& paths) {
  // The preflight runs nothing then, so the answer is never used.
  const auto skip = environment.Get("MOCKTAIL_SKIP_UPDATE_CHECK");
  if ((skip && !skip->empty() && *skip != "0") ||
      environment.HasNonEmpty("ROBLOX_LIB_PATH")) {
    return false;
  }
  const mocktail::compat::BuildIdResult self = RuntimeBuildId(environment);
  std::error_code error;
  const std::filesystem::path catalog = mocktail::update::RobloxCatalogPath(
      std::filesystem::read_symlink("/proc/self/exe", error),
      MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST);
  const mocktail::update::RobloxUpdateOffer offer =
      mocktail::update::ReadRobloxUpdateOffer(paths.data_root(), catalog,
                                              self ? self.build_id : "");
  if (offer.installed_name.empty() || offer.newer_name.empty()) return false;
  const bool refused = mocktail::runtime::QueryRobloxUpgradeAction(
                           offer.installed_name, nullptr) == "Required";
  if (refused) {
    std::cerr << "  [update] Roblox refuses " << offer.installed_name
              << "; installing " << offer.newer_name << " before starting\n";
  }
  return refused;
}

// Roblox stops old builds from joining. When the newest one also failed its
// test launch with this Nightcap, only a Nightcap update lets the user play.
NightcapGate RequireNightcapThatCanJoin(
    const mocktail::runtime::Environment& environment,
    const mocktail::runtime::RuntimePaths& paths,
    const std::optional<mocktail::runtime::SingleInstanceLock>& instance_lock) {
  const mocktail::compat::BuildIdResult self = RuntimeBuildId(environment);
  if (!self) return NightcapGate::kPlay;
  const mocktail::runtime::NightcapUpdateNeed need =
      mocktail::runtime::AssessNightcapUpdateNeed(
          paths, self.build_id, mocktail::runtime::QueryRobloxUpgradeAction);
  if (!need.required) return NightcapGate::kPlay;
  std::cerr << "  [update] Roblox stopped letting " << need.installed_roblox
            << " join, and " << need.newest_roblox
            << " failed its test launch with this Nightcap\n";
  if (!mocktail::runtime::FailureDialogsEnabled(environment)) {
    return NightcapGate::kPlay;
  }
  mocktail::runtime::NightcapUpdaterStatus status =
      mocktail::runtime::ReadNightcapUpdaterStatus(
          environment, paths, mocktail::runtime::NightcapCheck::kCached);
  // The last check can be 6 hours old, older than the release that fixes this.
  if (status.error.empty() && !status.newer &&
      status.installed_pending.empty()) {
    status = mocktail::runtime::ReadNightcapUpdaterStatus(
        environment, paths, mocktail::runtime::NightcapCheck::kForce);
  }
  const std::string heading = "Update Nightcap";
  std::string body = "Roblox no longer lets version " + need.installed_roblox +
                     " join games, and Roblox " + need.newest_roblox +
                     " needs a newer Nightcap.";
  if (!status.error.empty() || !status.newer) {
    std::cerr << "  [update] no newer Nightcap to install"
              << (status.error.empty() ? "" : ": " + status.error) << '\n';
    (void)mocktail::runtime::ShowWarningDialog(
        environment,
        body + (status.error.empty()
                    ? "\n\nThat Nightcap isn't out yet. You can still open "
                      "Roblox, but joining games may fail until it is."
                    : "\n\nNightcap could not check for that update: " +
                          status.error +
                          "\n\nYou can still open Roblox, but joining games "
                          "may fail."),
        heading);
    return NightcapGate::kPlay;
  }
  if (!status.can_install) {
    body += "\n\nNightcap " + status.latest + " is out. ";
    body += status.command.empty() ? status.note : "Update it with:";
    (void)mocktail::runtime::ShowWarningDialog(environment, body, heading,
                                               status.command, /*quits=*/true);
    return NightcapGate::kExit;
  }
  const std::optional<bool> update = mocktail::runtime::AskYesNo(
      environment, heading,
      body + "\n\nNightcap " + status.latest + " is ready to install.", "Quit",
      "Update");
  if (!update.value_or(false)) return NightcapGate::kExit;
  const mocktail::runtime::PayloadUpdatePreflightResult installed =
      mocktail::runtime::RunNightcapInstall(environment, paths);
  if (!installed) {
    std::cerr << "  [update] Nightcap update failed: "
              << (installed.details.empty() ? installed.error
                                            : installed.details)
              << '\n';
    (void)mocktail::runtime::ShowFailureDialog(
        environment, "Nightcap could not update itself.\n\n" +
                         (installed.details.empty() ? installed.error
                                                    : installed.details));
    return NightcapGate::kFailed;
  }
  // Same path, new file. The launch as it was started, read from /proc, so
  // this session's own setenv choices do not carry over.
  const auto appimage = environment.Get("APPIMAGE");
  const std::optional<mocktail::runtime::LaunchCommand> launch =
      mocktail::runtime::ReadLaunchCommand(getpid());
  if (status.kind == "appimage" && appimage && !appimage->empty() && launch &&
      !launch->environment.empty()) {
    std::cerr << "  [update] starting Nightcap " << status.latest << '\n';
    // exec drops whatever stdio still buffers.
    std::cout.flush();
    std::fflush(nullptr);
    std::string error;
    mocktail::runtime::LaunchCommand updated = *launch;
    nightcap::launcher::AddSkipLauncher(&updated.environment, nullptr);
    AddLauncherLink(&updated);
    if (instance_lock.has_value()) {
      instance_lock->WriteState(mocktail::runtime::kNightcapInstanceRestarting);
    }
    if (!mocktail::runtime::ReplaceProcess(*appimage, updated, &error)) {
      std::cerr << "  [update] cannot start the new AppImage: " << error
                << '\n';
    }
  }
  (void)mocktail::runtime::ShowWarningDialog(
      environment,
      "Nightcap " + status.latest + " is installed. Start Nightcap again to play.",
      "Nightcap updated", {}, /*quits=*/true);
  return NightcapGate::kExit;
}

// One line per plugin with how many flags it sets, then each conflict.
void PrintPluginFlags(const nightcap::plugins::MergedFlags& merged) {
  std::map<std::string, std::size_t> per_plugin;
  for (const auto& item : merged.sources.items()) {
    const std::string source = item.value().get<std::string>();
    if (source.rfind("plugin:", 0) == 0) ++per_plugin[source.substr(7)];
  }
  for (const auto& [plugin, count] : per_plugin) {
    std::cout << "  [plugins] " << plugin << " sets " << count
              << " FFlag(s) for this launch\n";
  }
  for (const std::string& note : merged.notes) {
    std::cout << "  [plugins] " << note << '\n';
  }
}

// Replaces this process with the launcher window, on Home or on its
// settings. Its Play and joins start Nightcap again. Returns only on failure.
std::string OpenLauncher(const mocktail::runtime::ProcessEnvironment& environment,
                         bool settings_page,
                         const std::vector<std::string>& game_arguments) {
  // The window finds and restarts a running Nightcap through these.
  setenv(mocktail::runtime::kInstanceLockVariable,
         mocktail::runtime::CurrentUserInstanceLockPath().c_str(), 1);
  if (mocktail::runtime::CanRestartFromSettings(environment)) {
    setenv(mocktail::runtime::kRestartProgramVariable,
           mocktail::runtime::CurrentExecutableIdentityPath().c_str(), 1);
  }
  setenv(nightcap::launcher::kPlayProgramVariable,
         mocktail::runtime::CurrentExecutableIdentityPath().c_str(), 1);
  std::cout.flush();
  std::cerr.flush();
  std::string error;
  mocktail::runtime::ExecSettingsWindow(environment, settings_page,
                                        game_arguments, &error);
  return error;
}

void StartLauncherInTray(const mocktail::runtime::ProcessEnvironment& environment) {
  const std::filesystem::path helper =
      mocktail::runtime::FindSettingsWindow(environment);
  if (helper.empty()) return;
  std::vector<std::string> variables = {
      std::string(mocktail::runtime::kInstanceLockVariable) + "=" +
          mocktail::runtime::CurrentUserInstanceLockPath().string(),
      std::string(nightcap::launcher::kPlayProgramVariable) + "=" +
          mocktail::runtime::CurrentExecutableIdentityPath().string()};
  if (mocktail::runtime::CanRestartFromSettings(environment)) {
    variables.push_back(
        std::string(mocktail::runtime::kRestartProgramVariable) + "=" +
        mocktail::runtime::CurrentExecutableIdentityPath().string());
  }
  for (char** entry = environ; *entry != nullptr; ++entry) {
    const std::string_view variable(*entry);
    // The game's window takes these.
    if (variable.rfind("XDG_ACTIVATION_TOKEN=", 0) != 0 &&
        variable.rfind("DESKTOP_STARTUP_ID=", 0) != 0) {
      variables.emplace_back(variable);
    }
  }
  std::string error;
  if (!mocktail::runtime::StartDetached(
          helper, &error,
          {{helper.string(), "--tray"}, std::move(variables), {}})) {
    std::cerr << "  [launcher] no tray icon: " << error << '\n';
  }
}

// Opens the launcher instead of the game when nothing asked for the game, or
// beside it in the tray.
void RunLauncher(const mocktail::runtime::CommandLineOptions& options, int argc,
                 char* argv[]) {
  const mocktail::runtime::ProcessEnvironment environment;
  nightcap::launcher::LauncherGate gate;
  gate.run_mode = options.mode == mocktail::runtime::CommandMode::kRun;
  gate.play = options.play;
  gate.has_link = !options.launch_request_json.empty();
  gate.headless =
      options.window_mode == mocktail::runtime::WindowMode::kHeadless;
  gate.force_run_latest = options.force_run_latest;
  gate.isolated_canary =
      environment.GetOr("MOCKTAIL_ISOLATED_CANARY", "0") == "1";
  gate.skip_requested =
      environment.GetOr(nightcap::launcher::kSkipLauncherVariable, "0") == "1";
  gate.from_launcher =
      std::getenv(nightcap::launcher::kFromLauncherVariable) != nullptr;
  if (!gate.run_mode || gate.headless || gate.force_run_latest ||
      gate.isolated_canary) {
    return;
  }
  const mocktail::runtime::RuntimeConfigLoadResult saved =
      mocktail::runtime::LoadRuntimeConfig(
          environment,
          mocktail::runtime::RuntimePaths::FromEnvironment(environment)
              .config_file());
  // A broken file is reported by the normal start below. --windowed
  // overrides the file's headless.
  if (!saved || (saved.config.headless() &&
                 options.window_mode !=
                     mocktail::runtime::WindowMode::kWindowed)) {
    return;
  }
  gate.open_game_directly = saved.config.open_game_directly();
  gate.minimizes_after_play = saved.config.minimizes_after_play();
  const bool show = nightcap::launcher::ShouldShowLauncher(gate);
  const bool tray = nightcap::launcher::ShouldStartInTray(gate);
  if (!show && !tray) return;
  // Beside a running game only the window may open, which raises a launcher
  // already there. Anything else reaches the "already running" message below.
  if (!show && mocktail::runtime::FindRunningInstance(
                   mocktail::runtime::CurrentUserInstanceLockPath())
                   .running) {
    return;
  }
  if (tray) {
    StartLauncherInTray(environment);
    return;
  }
  // Without a link these are all options, such as --windowed, that the game
  // started from the window must keep.
  const std::string error = OpenLauncher(
      environment, false, std::vector<std::string>(argv + 1, argv + argc));
  // The game must not inherit what only the window uses.
  unsetenv(nightcap::launcher::kPlayProgramVariable);
  unsetenv(mocktail::runtime::kInstanceLockVariable);
  unsetenv(mocktail::runtime::kRestartProgramVariable);
  std::cerr << "  [launcher] " << error << "; starting the game\n";
}

// Returns only when the launch options ask for nothing or cannot be applied.
void ApplyLaunchOptions(const mocktail::runtime::CommandLineOptions& options,
                        int argc, char* argv[]) {
  const mocktail::runtime::ProcessEnvironment environment;
  if (options.mode != mocktail::runtime::CommandMode::kRun ||
      options.force_run_latest ||
      std::getenv(nightcap::launch::kWrappedVariable) != nullptr ||
      environment.GetOr("MOCKTAIL_ISOLATED_CANARY", "0") == "1") {
    return;
  }
  const mocktail::runtime::RuntimeConfigLoadResult saved =
      mocktail::runtime::LoadRuntimeConfig(
          environment,
          mocktail::runtime::RuntimePaths::FromEnvironment(environment)
              .config_file());
  if (!saved || (saved.config.launch_wrapper().empty() &&
                 saved.config.launch_environment().empty())) {
    return;
  }
  // A running game takes this start's link, so nothing new starts.
  if (mocktail::runtime::FindRunningInstance(
          mocktail::runtime::CurrentUserInstanceLockPath())
          .running) {
    return;
  }
  nightcap::launch::Request request;
  request.wrapper = saved.config.launch_wrapper();
  request.variables = saved.config.launch_environment();
  request.self = mocktail::runtime::CurrentExecutableIdentityPath().string();
  request.link = options.raw_launch_argument;
  for (int index = 1; index < argc; ++index) {
    if (request.link != argv[index]) request.arguments.emplace_back(argv[index]);
  }
  for (char** entry = environ; *entry != nullptr; ++entry) {
    request.environment.emplace_back(*entry);
  }
  request.version = nightcap::launch::ProgramVersion;
  const nightcap::launch::Start start = nightcap::launch::PlanStart(request);
  for (const std::string& problem : start.problems) {
    std::cerr << "  [launch] " << problem << '\n';
  }
  if (start.program.empty()) return;
  std::cout.flush();
  std::cerr.flush();
  const std::string error = nightcap::launch::Run(start);
  std::cerr << "  [launch] " << error
            << "; starting without the launch options\n";
}

}  // namespace

int main(int argc, char* argv[]) {
  // Restarts reuse the old environment, where the proxy may since be off.
  if (std::getenv(mocktail::runtime::kNightcapProxyAddedVariable) != nullptr) {
    unsetenv("HTTPS_PROXY");
    unsetenv(mocktail::runtime::kNightcapProxyAddedVariable);
  }
  ConfigureHostDriverEnvironment();
  // vr.mode: auto asks SteamVR for a headset from a copy of this process.
  if (const char* probe = std::getenv(mocktail::vr::kHeadsetProbeEnvironment);
      probe != nullptr && std::string_view(probe) == "1") {
    return mocktail::vr::RunHeadsetProbeChild();
  }
  const auto process_started_at = std::chrono::system_clock::now();
  static std::string wrapped_link;
  static std::vector<char*> wrapped_argv;
  if (const char* link = std::getenv(nightcap::launch::kLinkVariable);
      link != nullptr && *link != '\0' &&
      std::getenv(nightcap::launch::kWrappedVariable) != nullptr &&
      std::none_of(argv + 1, argv + argc, [link](const char* argument) {
        return std::strcmp(argument, link) == 0;
      })) {
    wrapped_link = link;
    wrapped_argv.assign(argv, argv + argc);
    // Back behind the option it came with, if that is now without a value.
    auto at = wrapped_argv.end();
    for (auto word = wrapped_argv.begin() + 1; word != wrapped_argv.end();
         ++word) {
      const std::string_view option = *word;
      if ((option == "--launch-uri" || option == "--launch-request-json") &&
          (word + 1 == wrapped_argv.end() ||
           std::string_view(word[1]).rfind("--", 0) == 0)) {
        at = word + 1;
        break;
      }
    }
    wrapped_argv.insert(at, wrapped_link.data());
    wrapped_argv.push_back(nullptr);
    argv = wrapped_argv.data();
    ++argc;
  }
  mocktail::runtime::CommandLineParseResult command_line =
      mocktail::runtime::ParseCommandLine(argc, argv);
  if (!command_line) {
    std::cerr << command_line.error << "\n\n"
              << mocktail::runtime::CommandLineUsage(
                     command_line.options.program_name);
    // A browser or chat app starts Nightcap with no terminal to show this.
    if (command_line.launch_link_rejected) {
      // The launcher waits for this start: a lock left closed ends its wait.
      std::optional<mocktail::runtime::SingleInstanceLock> instance_lock;
      if (std::getenv(nightcap::launcher::kFromLauncherVariable) != nullptr) {
        instance_lock.emplace(
            mocktail::runtime::SingleInstanceLock::AcquireForCurrentUser());
        instance_lock->WriteState(mocktail::runtime::kNightcapInstanceClosed);
      }
      (void)mocktail::runtime::ShowFailureDialog(
          mocktail::runtime::ProcessEnvironment(),
          "Nightcap could not open that Roblox link.\n\n" + command_line.error);
    }
    return EXIT_FAILURE;
  }
  if (command_line.options.mode == mocktail::runtime::CommandMode::kHelp) {
    std::cout << mocktail::runtime::CommandLineUsage(
        command_line.options.program_name);
    return EXIT_SUCCESS;
  }
  if (command_line.options.mode == mocktail::runtime::CommandMode::kVersion) {
    std::cout << "Nightcap "
              << mocktail::runtime::FormatBuildVersion(
                     mocktail::runtime::CurrentSessionBuildInformation())
              << '\n';
    return EXIT_SUCCESS;
  }
  if (command_line.options.mode == mocktail::runtime::CommandMode::kSettings) {
    // The window reports a broken config itself, so it starts before the
    // config is loaded.
    const mocktail::runtime::ProcessEnvironment settings_environment;
    const std::string settings_error =
        OpenLauncher(settings_environment, true, {});
    std::cerr << settings_error << '\n';
    // Started from the app menu there is no terminal to read that on.
    mocktail::runtime::ShowFailureDialog(settings_environment, settings_error);
    return EXIT_FAILURE;
  }
  if (command_line.options.mode ==
      mocktail::runtime::CommandMode::kShowLocation) {
    const mocktail::Status shown =
        mocktail::runtime::ExternalLaunchBroker::ShowLocationInOwner({});
    if (shown.ok()) return EXIT_SUCCESS;
    std::cerr << "Cannot show the server location: " << shown.message()
              << '\n';
    return EXIT_FAILURE;
  }
  // A --launch-request-json document is not a link a restart can pass back.
  if (std::getenv(nightcap::launcher::kFromLauncherVariable) != nullptr &&
      nightcap::launcher::Launchable(command_line.options.raw_launch_argument)) {
    g_launcher_link = command_line.options.raw_launch_argument;
  }
  RunLauncher(command_line.options, argc, argv);
  ApplyLaunchOptions(command_line.options, argc, argv);
  if (!command_line.options.force_run_latest) RestartWithLocalProxy();
  // Whatever this game starts gets the options afresh. A restart in place
  // still reads the marker from /proc and stays inside the wrapper.
  unsetenv(nightcap::launch::kWrappedVariable);
  // Normalize inherited process state before bootstrap or helpers can create
  // threads. Keep research/canary resource limits under their caller's control.
  const std::string process_launch_diagnostics =
      mocktail::runtime::ApplyInteractiveProcessLaunchPolicy();
  std::string command_line_error;
  if (!mocktail::runtime::ApplySupportedLaunchPolicy(true,
                                                     &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  if (!mocktail::runtime::ApplyCommandLineEnvironment(command_line.options,
                                                      &command_line_error)) {
    std::cerr << command_line_error << '\n';
    return EXIT_FAILURE;
  }

  const mocktail::runtime::ProcessEnvironment environment;
  const bool vr_requested = environment.HasNonEmpty("MOCKTAIL_VR_ENABLED");
  mocktail::runtime::SetRobloxCookieWarningHandler(
      [](std::string_view message) {
        (void)mocktail::runtime::ShowWarningDialog(
            mocktail::runtime::ProcessEnvironment(), message);
      });
  const std::string built_in_compatibility_manifest = environment.GetOr(
      "MOCKTAIL_UPDATE_COMPATIBILITY_PATH",
      environment.GetOr("MOCKTAIL_COMPATIBILITY_MANIFEST",
                        MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST));
  const mocktail::runtime::RuntimePaths paths =
      mocktail::runtime::RuntimePaths::FromEnvironment(environment);
  if (command_line.options.force_run_latest) {
    std::cerr << "[runtime] WARNING: latest Roblox will run once without "
                 "approval and will not become the active payload\n";
    const mocktail::runtime::PayloadUpdatePreflightResult force_latest =
        mocktail::runtime::RunPayloadUpdatePreflight(environment, paths, true);
    if (!force_latest) {
      std::cerr << "[FATAL] " << force_latest.error;
      if (!force_latest.details.empty()) {
        std::cerr << ": " << force_latest.details;
      }
      std::cerr << '\n';
      return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
  }
  std::optional<mocktail::runtime::RobloxExperienceLaunchRequest>
      external_launch_request;
  if (!command_line.options.launch_request_json.empty()) {
    external_launch_request.emplace();
    const mocktail::Status launch_status =
        mocktail::runtime::ParseRobloxExperienceLaunchJson(
            command_line.options.launch_request_json,
            &*external_launch_request);
    if (!launch_status.ok()) {
      std::cerr << "[FATAL] Invalid controlled website launch request\n";
      return EXIT_FAILURE;
    }
  }
  mocktail::runtime::ScrubCommandLineLaunchArguments(&command_line.options,
                                                     argc, argv);
  if (char* link = std::getenv(nightcap::launch::kLinkVariable)) {
    SecureErase(link, std::strlen(link));
  }

  // Reject --vr in a build without OpenXR before touching any data or state
  // directories. A vr.enabled config is checked once the config is loaded.
  const std::string vr_request = environment.GetOr("MOCKTAIL_VR_ENABLED", "");
  if ((vr_request == "1" || vr_request == "true" || vr_request == "on") &&
      !mocktail::vr::IsOpenXrSupportCompiled()) {
    std::cerr << "  [vr] This build does not include OpenXR support. "
                 "Use a VR-enabled build of Mocktail; refusing to start "
                 "Roblox with --vr in a non-VR build.\n";
    return EXIT_FAILURE;
  }
  mocktail::runtime::SessionLog session_log;
  mocktail::runtime::FailureSupportBundleGuard support_bundle_guard(
      environment, paths, true);
  std::optional<mocktail::runtime::SingleInstanceLock> instance_lock;
  ExternalLaunchBrokerScope external_launch_broker;
  mocktail::runtime::ExternalLaunchBrokerOptions broker_options;
  const bool isolated_canary =
      environment.GetOr("MOCKTAIL_ISOLATED_CANARY", "0") == "1";
  if (isolated_canary && external_launch_request.has_value()) {
    std::cerr << "[FATAL] Website launches are unavailable inside isolated "
                 "canary\n";
    return EXIT_FAILURE;
  }
  {
    instance_lock.emplace(
        mocktail::runtime::SingleInstanceLock::AcquireForLaunch(environment,
                                                                paths));
    if (!instance_lock->acquired()) {
      if (!isolated_canary && instance_lock->already_running() &&
          external_launch_request.has_value()) {
        const mocktail::Status forward_status =
            mocktail::runtime::ExternalLaunchBroker::ForwardToOwner(
                broker_options, *external_launch_request);
        if (forward_status.ok()) {
          std::cout << "  [launch] sent website join to running Mocktail\n";
          support_bundle_guard.SetExitCode(EXIT_SUCCESS);
          return EXIT_SUCCESS;
        }
        std::cerr << "[FATAL] Cannot send website join to running Mocktail: "
                  << forward_status.message() << '\n';
        (void)mocktail::runtime::ShowFailureDialog(
            environment,
            "Nightcap is already running, but the requested experience "
            "could not be sent to it.");
      } else if (instance_lock->already_running()) {
        std::cerr << "[FATAL] Mocktail is already running for this user\n";
        (void)mocktail::runtime::ShowFailureDialog(
            environment, "An instance of Nightcap is already running.");
      } else {
        std::cerr << "[FATAL] " << instance_lock->error() << '\n';
        (void)mocktail::runtime::ShowFailureDialog(
            environment, "Nightcap could not acquire its launch lock.");
      }
      return EXIT_FAILURE;
    }
    mocktail::window::SetShownListener(
        [](void* lock) {
          static_cast<mocktail::runtime::SingleInstanceLock*>(lock)->WriteState(
              mocktail::runtime::kNightcapInstanceShown);
        },
        &*instance_lock);
  }
  std::optional<mocktail::runtime::SingleInstanceLock> roblox_data_lock;
  {
    std::error_code lock_directory_error;
    std::filesystem::create_directories(paths.android_runtime_root(),
                                        lock_directory_error);
    const std::filesystem::path data_lock_path =
        mocktail::runtime::RobloxDataLockPath(paths);
    roblox_data_lock.emplace(
        mocktail::runtime::SingleInstanceLock::Acquire(data_lock_path));
    if (roblox_data_lock->already_running()) {
      std::cout << "  [runtime] waiting for the Roblox cache clear to finish\n"
                << std::flush;
      roblox_data_lock.reset();
      roblox_data_lock.emplace(mocktail::runtime::AcquireRobloxDataLock(
          data_lock_path, std::chrono::seconds(30)));
    }
    if (!roblox_data_lock->acquired()) {
      std::cerr << "[FATAL] Roblox data is in use"
                << (roblox_data_lock->already_running()
                        ? std::string(" by another Nightcap or a cache clear")
                        : ": " + roblox_data_lock->error())
                << '\n';
      (void)mocktail::runtime::ShowFailureDialog(
          environment,
          "Nightcap could not start because another Nightcap is using its "
          "Roblox data, or its cache is being cleared.");
      return EXIT_FAILURE;
    }
    const char* android_id_override = std::getenv("MOCKTAIL_ANDROID_ID");
    if (android_id_override == nullptr || android_id_override[0] == '\0') {
      const mocktail::runtime::AndroidDeviceId android_id =
          mocktail::runtime::LoadOrCreateAndroidDeviceId(
              paths.android_runtime_root() / "android_id");
      if (!android_id ||
          setenv("MOCKTAIL_ANDROID_ID", android_id.value.c_str(), 1) != 0) {
        std::cerr << "[FATAL] Cannot prepare the Android device ID: "
                  << (android_id ? "cannot export it" : android_id.error)
                  << '\n';
        return EXIT_FAILURE;
      }
    }
  }
  const mocktail::runtime::RuntimeConfigBootstrapResult config_bootstrap =
      mocktail::runtime::EnsureRuntimeConfigFile(paths.config_file());
  if (!config_bootstrap) {
    std::cerr << "[FATAL] Cannot prepare " << paths.config_file() << ": "
              << config_bootstrap.error << '\n';
    (void)mocktail::runtime::ShowFailureDialog(
        environment, "Nightcap could not prepare its configuration.");
    return EXIT_FAILURE;
  }
  const std::shared_ptr<const mocktail::runtime::Environment> unexported =
      mocktail::runtime::CopyProcessEnvironment();
  // Taken before the settings are read, so a save made during the update or
  // while Roblox loads still reaches the running game.
  const mocktail::runtime::OverlayConfigReloader::Baseline overlay_baseline =
      mocktail::runtime::OverlayConfigReloader::Snapshot(paths.config_file());
  mocktail::runtime::RuntimeConfigLoadResult runtime_config =
      mocktail::runtime::LoadRuntimeConfig(environment, paths.config_file());
  if (!runtime_config) {
    std::cerr << "[FATAL] Cannot load " << paths.config_file() << ": "
              << runtime_config.error << '\n';
    (void)mocktail::runtime::ShowFailureDialog(
        environment, "Nightcap could not load its configuration.");
    return EXIT_FAILURE;
  }
  for (const mocktail::runtime::IgnoredConfigKey& ignored :
       runtime_config.ignored) {
    std::cerr << "  [config] ignoring " << ignored.key
              << ", which this version cannot use: " << ignored.reason << '\n';
  }
  if (runtime_config.config.vr_mode() == mocktail::runtime::VrMode::kAuto) {
    std::error_code self_error;
    const std::filesystem::path self =
        std::filesystem::read_symlink("/proc/self/exe", self_error);
    const mocktail::vr::HeadsetDetection detection =
        mocktail::vr::DetectSteamVrHeadset(self_error ? std::string()
                                                      : self.string());
    std::cerr << "  [vr] vr.mode is auto: " << detection.reason
              << (detection.headset ? "; starting in VR\n"
                                    : "; starting on the desktop\n");
    if (detection.headset) {
      // A detected headset is not an explicit --vr: a Roblox build without
      // VR support still starts on the desktop.
      if (setenv("MOCKTAIL_VR_ENABLED", "1", 1) != 0) {
        std::cerr << "[FATAL] Cannot enable VR for the detected headset\n";
        return EXIT_FAILURE;
      }
      runtime_config = mocktail::runtime::LoadRuntimeConfig(
          environment, paths.config_file());
      if (!runtime_config) {
        std::cerr << "[FATAL] Cannot load " << paths.config_file() << ": "
                  << runtime_config.error << '\n';
        return EXIT_FAILURE;
      }
    }
  }
  if (runtime_config.config.vr_enabled() &&
      !mocktail::vr::IsOpenXrSupportCompiled()) {
    std::cerr << "  [vr] This build does not include OpenXR support, but "
                 "VR is on; set vr.mode to off or auto in "
              << paths.config_file()
              << ".\n";
    return EXIT_FAILURE;
  }
  if (runtime_config.config.use_system_proxy()) {
    const mocktail::runtime::SystemProxyResult system_proxy =
        mocktail::runtime::ResolveSystemProxy();
    const std::string proxy_host = system_proxy.proxy.has_value()
                                       ? system_proxy.proxy->host
                                       : std::string();
    const std::string proxy_port =
        system_proxy.proxy.has_value()
            ? std::to_string(system_proxy.proxy->port)
            : std::string();
    const std::string proxy_scheme = system_proxy.proxy.has_value()
                                         ? system_proxy.proxy->scheme
                                         : std::string();
    if (!system_proxy ||
        setenv("MOCKTAIL_HTTP_PROXY_HOST", proxy_host.c_str(), 1) != 0 ||
        setenv("MOCKTAIL_HTTP_PROXY_PORT", proxy_port.c_str(), 1) != 0 ||
        setenv("MOCKTAIL_HTTP_PROXY_SCHEME", proxy_scheme.c_str(), 1) != 0 ||
        setenv("MOCKTAIL_HTTP_PROXY_USERNAME", "", 1) != 0 ||
        setenv("MOCKTAIL_HTTP_PROXY_PASSWORD", "", 1) != 0) {
      std::cerr << "[FATAL] Cannot resolve host system proxy";
      if (!system_proxy.error.empty()) {
        std::cerr << ": " << system_proxy.error;
      }
      std::cerr << '\n';
      return EXIT_FAILURE;
    }
    runtime_config = mocktail::runtime::LoadRuntimeConfig(
        environment, paths.config_file());
    if (!runtime_config) {
      std::cerr << "[FATAL] Cannot apply host system proxy: "
                << runtime_config.error << '\n';
      return EXIT_FAILURE;
    }
  }
  if (runtime_config.config.has_unsafe_detached_thread_overrides()) {
    std::cerr << "[FATAL] Unsupported detached legacy thread overrides:\n";
    for (const std::string& name :
         runtime_config.config.unsafe_detached_thread_overrides()) {
      std::cerr << "  - " << name << '\n';
    }
    std::cerr << "  Supported runtime requires synchronous or owned worker "
                 "execution.\n";
    (void)mocktail::runtime::ShowFailureDialog(
        environment,
        "Nightcap cannot start with unsupported legacy thread "
        "overrides enabled.");
    return EXIT_FAILURE;
  }
  if (!mocktail::runtime::ApplyGraphicsLaunchPolicy(&runtime_config.config,
                                                    &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  mocktail::runtime::FailureDialogMonitor failure_dialog;
  mocktail::runtime::MemoryLimitWatchdog memory_limit_watchdog;
  const bool use_memory_limit =
      runtime_config.config.performance().memory_limit_enabled();
  const std::uint64_t memory_limit_bytes =
      use_memory_limit
          ? runtime_config.config.performance().memory_limit_bytes()
          : 0;
  {
    session_log = mocktail::runtime::SessionLog::Start(
        environment, paths, process_started_at);
    if (session_log) {
      std::cout << session_log.Header(
                       environment, paths,
                       runtime_config.config.graphics_backend_name())
                << std::flush;
    } else if (session_log.attempted()) {
      std::cerr << "  [session] automatic logging unavailable: "
                << session_log.error() << '\n';
    }
    std::cout << process_launch_diagnostics << std::flush;
    if (const char* note = std::getenv(nightcap::launch::kNoteVariable);
        note != nullptr && *note != '\0') {
      std::cout << "  [launch] " << note << '\n';
    }
    if (!mocktail::compat::InstallCrashReporter()) {
      std::cerr << "  [crash] reporter unavailable\n";
    }
    if (!mocktail::compat::IgnoreBrokenPipes()) {
      std::cerr << "  [crash] cannot ignore SIGPIPE; a closed pipe will "
                   "kill the process\n";
    }
    mocktail::runtime::InstallCpuLimitDiagnostics();
    mocktail::runtime::LogProcessDiagnostics(
        mocktail::runtime::ProcessDiagnosticStage::kStartup);
    // After the session log, whose writer forks without exec and would
    // otherwise keep the launch program's pipe open.
    if (!isolated_canary) {
      (void)mocktail::runtime::StartLaunchProgram(environment);
    }
  }
  // Before the CA bundle adds its own: what is here is the user's.
  const std::string user_env_fflags =
      environment.GetOr("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON", "{}");
  if (runtime_config.config.ca_bundle()) {
    std::string ca_bundle_overrides;
    if (!mocktail::runtime::MergeCaBundleClientSettingsOverrides(
            environment.GetOr("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON", "{}"),
            &ca_bundle_overrides, &command_line_error) ||
        setenv("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON",
               ca_bundle_overrides.c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot apply CA bundle client settings: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    std::cout << "  [network] Roblox trusts " << *runtime_config.config.ca_bundle()
              << " instead of its built-in CAs\n";
  }
  {
    if (const std::optional<int> framerate_cap =
            mocktail::runtime::RobloxSettingsFramerateCap(
                runtime_config.config.frame_rate())) {
      std::string framerate_error;
      if (mocktail::runtime::WriteRobloxFramerateCap(
              paths.android_data_root(), *framerate_cap, &framerate_error)) {
        std::cout << "  [runtime] Roblox frame-rate cap=" << *framerate_cap
                  << '\n';
      } else {
        std::cerr << "  [runtime] cannot set Roblox frame-rate cap: "
                  << framerate_error << '\n';
      }
    }
    if (const std::string quality =
            mocktail::runtime::DescribeRobloxQualitySettings(
                paths.android_data_root());
        !quality.empty()) {
      std::cout << "  [runtime] Roblox saved graphics quality: " << quality
                << '\n';
    }
  }
  if (!mocktail::runtime::ExportNetworkProxyEnvironment(
          runtime_config.config, &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  mocktail::compat::SetNightcapLocalProxy(
      mocktail::runtime::LocalProxyPort(runtime_config.config.network_proxy())
          .value_or(0));
  if (config_bootstrap.created()) {
    std::cout << "  [runtime] created first-run configuration: "
              << paths.config_file() << '\n';
  }
  if (runtime_config.config.use_system_proxy()) {
    if (runtime_config.config.network_proxy().has_value()) {
      std::cout << "  [network] system proxy="
                << mocktail::runtime::BuildNetworkProxyUrl(
                       *runtime_config.config.network_proxy())
                << '\n';
    } else {
      std::cout << "  [network] system proxy=direct\n";
    }
  }
  std::cout << "  [runtime] graphics backend="
            << runtime_config.config.graphics_backend_name()
            << (runtime_config.config.graphics_backend() ==
                        mocktail::runtime::GraphicsBackend::kSystem
                    ? " (EGL/OpenGL ES)"
                    : "")
            << '\n';
  ConfigureLinuxulatorAudio(paths);
  WarnAboutLinuxulatorShadowHome(environment);

  // Register before starting helper processes or loading the Android payload.
  // libgamemode caches its shared
  // D-Bus connection, so the first use must happen in the final game process.
  const mocktail::runtime::GameModePolicy game_mode_policy =
      runtime_config.config.performance().game_mode;
  mocktail::runtime::GameModeSession game_mode_session =
      mocktail::runtime::GameModeSession::Start(game_mode_policy);
  switch (game_mode_session.state()) {
    case mocktail::runtime::GameModeSessionState::kActive:
      std::cout << "  [gamemode] performance request active\n";
      break;
    case mocktail::runtime::GameModeSessionState::kDeclinedCorePinning:
      std::cout << "  [gamemode] released: it pinned this process to a subset "
                   "of the CPUs, which concentrates the worker pool. Set "
                   "pin_cores=no in ~/.config/gamemode.ini to keep GameMode, "
                   "or performance.gamemode: on to accept the pinning\n";
      break;
    case mocktail::runtime::GameModeSessionState::kAlreadyActive:
      std::cout << "  [gamemode] already active for this process\n";
      break;
    case mocktail::runtime::GameModeSessionState::kUnavailable:
    case mocktail::runtime::GameModeSessionState::kRequestFailed:
      if (game_mode_policy == mocktail::runtime::GameModePolicy::kOn) {
        std::cerr << "  [gamemode] requested but unavailable: "
                  << game_mode_session.detail()
                  << "; continuing without GameMode\n";
      } else {
        std::cout << "  [gamemode] unavailable; continuing normally\n";
      }
      break;
    case mocktail::runtime::GameModeSessionState::kDisabled:
      std::cout << "  [gamemode] disabled by runtime policy\n";
      break;
    case mocktail::runtime::GameModeSessionState::kStopped:
    case mocktail::runtime::GameModeSessionState::kStopFailed:
      break;
  }
  failure_dialog = mocktail::runtime::FailureDialogMonitor::Start(
      environment, "Nightcap could not start Roblox.");
  failure_dialog.SetLogFolder(paths.logs_root() / "sessions");
  if (instance_lock.has_value()) {
    failure_dialog.SetInstanceLock(instance_lock->path());
  }
  if (session_log) {
    failure_dialog.SetSessionLog(session_log.path());
  }
  if (use_memory_limit) {
    if (!memory_limit_watchdog.Start(memory_limit_bytes, &command_line_error)) {
      failure_dialog.SetMessage(
          "Nightcap could not start its memory safety monitor.");
      std::cerr << "[FATAL] " << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    std::cout << "  [memory] RSS+swap watchdog active at "
              << runtime_config.config.performance().memory_limit_mb
              << " MiB\n";
  }
  const bool uses_managed_payload =
      !environment.HasNonEmpty("ROBLOX_LIB_PATH") &&
      runtime_config.config.roblox_library_path() ==
          std::filesystem::path("rbx_bin/libroblox.so");
  if (!uses_managed_payload &&
      !environment.HasNonEmpty("MOCKTAIL_ASSET_PATH")) {
    const std::filesystem::path adjacent_assets =
        mocktail::runtime::ResolveAdjacentRobloxAssetPath(
            runtime_config.config.roblox_library_path(),
            paths.working_directory());
    if (adjacent_assets.empty() ||
        setenv("MOCKTAIL_ASSET_PATH", adjacent_assets.c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot bind assets to explicit Roblox library\n";
      return EXIT_FAILURE;
    }
    std::cout << "  [runtime] explicit Roblox library uses adjacent assets: "
              << adjacent_assets << '\n';
  }
  mocktail::runtime::BackgroundPayloadUpdate background_update;
  if (uses_managed_payload) {
    if (setenv("MOCKTAIL_GRAPHICS_BACKEND",
               runtime_config.config.graphics_backend_name().c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot configure the Roblox update graphics backend\n";
      return EXIT_FAILURE;
    }
    failure_dialog.SetMessage(
        "Nightcap could not update or verify the Roblox installation.");
    const auto preflight_started = std::chrono::steady_clock::now();
    const mocktail::runtime::PayloadUpdatePreflightResult update_preflight =
        mocktail::runtime::RunPayloadUpdatePreflight(
            environment, paths, false,
            InstalledRobloxIsRefused(environment, paths));
    LogStartupStep("update_check", preflight_started);
    if (!update_preflight) {
      std::cerr << "[FATAL] " << update_preflight.error;
      if (!update_preflight.details.empty()) {
        std::cerr << ": " << update_preflight.details;
        failure_dialog.SetMessage(
            "Nightcap could not update or verify the Roblox installation.\n\n" +
            mocktail::runtime::DescribeUpdateFailure(
                update_preflight.details));
      }
      std::cerr << '\n';
      return EXIT_FAILURE;
    }
    if (!environment.HasNonEmpty("MOCKTAIL_ISOLATED_CANARY")) {
      const NightcapGate gate =
          RequireNightcapThatCanJoin(environment, paths, instance_lock);
      if (gate != NightcapGate::kPlay) {
        // The gate showed its own dialog.
        failure_dialog.MarkSuccessful();
        if (gate == NightcapGate::kExit) {
          support_bundle_guard.Disarm();
          if (instance_lock.has_value()) {
            instance_lock->WriteState(
                mocktail::runtime::kNightcapInstanceClosed);
          }
        }
        return gate == NightcapGate::kFailed ? EXIT_FAILURE : EXIT_SUCCESS;
      }
    }
    failure_dialog.SetMessage("Nightcap could not finish starting Roblox.");
    background_update.Start(environment, paths, std::chrono::minutes(30),
                            mocktail::runtime::QueryRobloxUpgradeAction);
  }
  if (!mocktail::runtime::ExportRuntimePathEnvironment(paths,
                                                       &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  const mocktail::Status window_state_status =
      mocktail::window::ConfigureWindowStatePersistence(paths.state_root() /
                                                        "window-state.json");
  if (!window_state_status.ok()) {
    std::cerr << "[FATAL] Cannot configure window state persistence: "
              << window_state_status.message() << '\n';
    return EXIT_FAILURE;
  }
  std::filesystem::path app_storage_file;
  std::vector<mocktail::runtime::OtaPatchSeed> ota_patches;
  {
    const mocktail::runtime::InputCapabilityConfig& input =
        runtime_config.config.input_capabilities();
    const std::string platform_profile =
        mocktail::runtime::BuildPlatformProfileRevision(
            runtime_config.config.device_profile().cache_key,
            input.touch_enabled, input.mouse_enabled, input.keyboard_enabled);
    const mocktail::runtime::PlatformCacheMigrationResult cache_migration =
        mocktail::runtime::MigratePlatformProfileCaches(environment, paths,
                                                        platform_profile);
    if (!cache_migration) {
      std::cerr << "[FATAL] Platform cache migration failed: "
                << cache_migration.error << '\n';
      return EXIT_FAILURE;
    }
    app_storage_file = cache_migration.app_storage_file;
    setenv("MOCKTAIL_APP_STORAGE_FILE_INTERNAL", app_storage_file.c_str(), 1);
    if (cache_migration.transitioned) {
      std::cout << "  [runtime] platform cache profile transitioned; "
                << "refreshable identity and policy caches invalidated="
                << (cache_migration.app_storage_updated ? 1 : 0) << '\n';
    }
  }
  const bool needs_active_library =
      !environment.HasNonEmpty("ROBLOX_LIB_PATH") &&
      runtime_config.config.roblox_library_path() ==
          std::filesystem::path("rbx_bin/libroblox.so");
  const bool needs_active_assets =
      !environment.HasNonEmpty("MOCKTAIL_ASSET_PATH");
  if (needs_active_library || needs_active_assets) {
    const mocktail::runtime::ActivePayloadPaths active =
        paths.ResolveActivePayload();
    if (!active) {
      std::cerr << "[FATAL] Cannot resolve " << paths.active_payload_manifest()
                << ": " << active.error << '\n';
      return EXIT_FAILURE;
    }
    if (active.active) {
      if (uses_managed_payload &&
          !mocktail::runtime::PrepareManagedPayloadWorkingDirectory(
              paths, active, &command_line_error)) {
        std::cerr << "[FATAL] " << command_line_error << '\n';
        return EXIT_FAILURE;
      }
      if ((needs_active_library &&
           setenv("ROBLOX_LIB_PATH", active.roblox_library.c_str(), 1) != 0) ||
          (needs_active_assets &&
           setenv("MOCKTAIL_ASSET_PATH", active.assets_content.c_str(), 1) !=
               0)) {
        std::cerr << "[FATAL] Cannot activate resolved Roblox payload\n";
        return EXIT_FAILURE;
      }
      if (uses_managed_payload) {
        bool use_external_profile = !active.compatibility_manifest.empty();
        if (use_external_profile) {
          const mocktail::compat::BuildIdResult active_build_id =
              mocktail::compat::ReadElfBuildId(active.roblox_library.string());
          if (!active_build_id) {
            std::cerr << "[FATAL] Cannot identify active Roblox payload: "
                      << active_build_id.error << '\n';
            return EXIT_FAILURE;
          }
          // Built-in profiles supersede stale probation receipts and never
          // use external overrides. A retired build gets neither.
          use_external_profile =
              mocktail::compat::FindHostAbiProfile(active_build_id.build_id) ==
                  nullptr &&
              !mocktail::compat::IsRetiredRobloxBuild(active_build_id.build_id);
        }
        if (use_external_profile) {
          if (setenv("MOCKTAIL_COMPATIBILITY_MANIFEST",
                     active.compatibility_manifest.c_str(), 1) != 0 ||
              setenv("MOCKTAIL_HOST_ABI_PROFILE_FILE",
                     active.host_abi_profile.c_str(), 1) != 0 ||
              setenv("MOCKTAIL_HOST_ABI_APPROVAL_RECEIPT",
                     active.host_abi_approval_receipt.c_str(), 1) != 0) {
            std::cerr
                << "[FATAL] Cannot activate approved Roblox ABI profile\n";
            return EXIT_FAILURE;
          }
        } else if (setenv("MOCKTAIL_COMPATIBILITY_MANIFEST",
                          built_in_compatibility_manifest.c_str(), 1) != 0 ||
                   unsetenv("MOCKTAIL_HOST_ABI_PROFILE_FILE") != 0 ||
                   unsetenv("MOCKTAIL_HOST_ABI_APPROVAL_RECEIPT") != 0) {
          std::cerr << "[FATAL] Cannot activate built-in Roblox ABI profile\n";
          return EXIT_FAILURE;
        }
      }
      runtime_config = mocktail::runtime::LoadRuntimeConfig(
          environment, paths.config_file());
      if (!runtime_config) {
        std::cerr << "[FATAL] Cannot resolve runtime configuration: "
                  << runtime_config.error << '\n';
        return EXIT_FAILURE;
      }
    }
  }
  if (!mocktail::runtime::ExportRuntimeConfigEnvironment(runtime_config.config,
                                                         &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  if (!environment.HasNonEmpty("MOCKTAIL_NATIVE_SET_DEFAULT_POLICY_FILE") &&
      setenv("MOCKTAIL_NATIVE_SET_DEFAULT_POLICY_FILE", "1", 1) != 0) {
    std::cerr << "[FATAL] Cannot enable Roblox default app-policy file\n";
    return EXIT_FAILURE;
  }
  std::cout << "  [runtime] device profile="
            << runtime_config.config.device_profile().name << " class="
            << mocktail::runtime::DeviceClassName(
                   runtime_config.config.device_profile().device_class)
            << " model=\""
            << runtime_config.config.device_profile().display_name << "\"\n";
  mocktail::compat::PayloadCompatibilityResult compatibility;
  bool vr_active = false;
  {
    const std::string compatibility_manifest =
        environment.GetOr("MOCKTAIL_COMPATIBILITY_MANIFEST",
                          MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST);
    compatibility = mocktail::compat::CheckPayloadCompatibility(
        runtime_config.config.roblox_library_path().string(),
        compatibility_manifest,
        command_line.options.allow_unverified_build,
        (paths.cache_root() / mocktail::compat::kFileDigestRecordDirectory)
            .string());
    if (!compatibility) {
      std::cerr << "[FATAL] " << compatibility.error << '\n';
      return EXIT_FAILURE;
    }
    const mocktail::Status vr_support =
        runtime_config.config.vr_enabled()
            ? mocktail::vr::CheckRobloxVrSupport(
                  runtime_config.config.roblox_library_path().string())
            : mocktail::Status::Ok();
    if (runtime_config.config.vr_enabled() && vr_requested &&
        !vr_support.ok()) {
      // An explicit --vr that cannot work is a user error, not something to
      // silently ignore.
      std::cerr << "[FATAL] VR is not available for Roblox "
                << compatibility.profile.version_name << " (version "
                << compatibility.profile.version_code << ", Build ID "
                << compatibility.build_id << "): " << vr_support.message()
                << "\n  Launch without --vr.\n";
      return EXIT_FAILURE;
    }
    vr_active = runtime_config.config.vr_enabled() && vr_support.ok();
    if (runtime_config.config.vr_enabled() && !vr_active) {
      std::cerr << "  [vr] Roblox " << compatibility.profile.version_name
                << " (Build ID " << compatibility.build_id
                << ") has no usable VR: " << vr_support.message()
                << "; continuing without VR\n";
      if (setenv("MOCKTAIL_VR_ENABLED", "0", 1) != 0) {
        std::cerr << "[FATAL] Cannot disable VR for this Roblox build\n";
        return EXIT_FAILURE;
      }
    }
    if (vr_active) {
      std::string vr_settings_error;
      if (mocktail::runtime::WriteRobloxVrEnabled(paths.android_data_root(),
                                                  &vr_settings_error)) {
        std::cerr << "  [vr] Roblox VR setting is on\n";
      } else {
        std::cerr << "  [vr] cannot turn on Roblox's VR setting: "
                  << vr_settings_error << '\n';
      }
      const mocktail::vr::VrBackendMode vr_backend_mode =
          mocktail::vr::ResolveVrBackendMode(true);
      std::cerr << "  [vr] experimental backend="
                << mocktail::vr::VrBackendModeName(vr_backend_mode)
                << ": Roblox renders both eyes through its DebugDeviceVR "
                   "debug device (Build ID "
                << compatibility.build_id << ")";
      if (vr_backend_mode == mocktail::vr::VrBackendMode::kXrOutput) {
        std::cerr << "; eye images are submitted to the active OpenXR runtime "
                     "as a projection layer. Start WiVRn or SteamVR/ALVR and "
                     "connect the headset "
                     "before launching.\n";
      } else {
        std::cerr << "; OpenXR output is disabled in this diagnostic mode "
                     "(MOCKTAIL_VR_BACKEND=native).\n";
      }
    }
    const std::filesystem::path fflags_path =
        paths.config_root() / "fflags.json";
    const std::string env_fflags =
        environment.GetOr("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON", "{}");
    const auto fflags =
        mocktail::services::LoadAndMergeFflagsFile(fflags_path, env_fflags);
    if (!fflags.error.empty()) {
      std::cerr << "[FATAL] Cannot load FFlag overrides from " << fflags_path
                << ": " << fflags.error << '\n';
      return EXIT_FAILURE;
    }
    if (fflags.loaded) {
      std::cout << "  [runtime] loaded " << fflags.count
                << " FFlag overrides from " << fflags_path << '\n';
    }
    // Plugin flags go under the user's and over Nightcap's defaults, which
    // the merges below fill in only where nothing is set.
    // Only what the CA bundle added: nothing may change that.
    const nlohmann::json fixed = nightcap::plugins::AddedFlags(
        nlohmann::json::parse(user_env_fflags, nullptr, false, true),
        nlohmann::json::parse(env_fflags, nullptr, false, true));
    nlohmann::json user = nlohmann::json::parse(fflags.json, nullptr, false, true);
    for (const auto& item : fixed.items()) user.erase(item.key());
    const nightcap::plugins::MergedFlags with_plugins =
        nightcap::plugins::MergePluginFlags(
            fixed, user,
            nightcap::plugins::ResolvePluginFlags(paths.config_root() / "plugins"));
    PrintPluginFlags(with_plugins);
    setenv("NIGHTCAP_FFLAG_SOURCES", with_plugins.sources.dump().c_str(), 1);
    const std::string user_and_plugin_flags = with_plugins.values.dump();
    std::string client_settings_overrides;
    std::vector<std::string> kept_fflag_overrides;
    if (!mocktail::runtime::MergeRuntimeClientSettingsOverrides(
            vr_active ? runtime_config.config.vr_frame_rate()
                      : runtime_config.config.frame_rate(),
            runtime_config.config.performance(), user_and_plugin_flags,
            &client_settings_overrides, &command_line_error,
            &kept_fflag_overrides)) {
      std::cerr << "[FATAL] Cannot apply runtime client-settings policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    for (const std::string& name : kept_fflag_overrides) {
      const std::string source = with_plugins.sources.value(name, "user");
      std::cout << "  [runtime] keeping " << name << " from "
                << (source.rfind("plugin:", 0) == 0
                        ? "plugin " + source.substr(7)
                        : fflags_path.string())
                << " over the performance preset\n";
    }
    std::string audio_capture_overrides;
    if (!mocktail::runtime::MergeAudioCaptureClientSettingsOverrides(
            runtime_config.config.microphone_enabled(),
            client_settings_overrides, &audio_capture_overrides,
            &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply microphone permission policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    if (!mocktail::runtime::MergeVrClientSettingsOverrides(
            vr_active, audio_capture_overrides,
            &audio_capture_overrides, &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply VR policy: " << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    if (setenv("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON",
               audio_capture_overrides.c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot export runtime client-settings policy\n";
      return EXIT_FAILURE;
    }
    std::cout << "  [runtime] HttpClient compatibility mode enabled: "
                 "generic LuaApp retry and RuntimeMutexRv disabled\n";
    std::string fast_flags_overrides;
    if (!mocktail::runtime::MergeCrashReportFastFlagsOverrides(
            environment.GetOr("MOCKTAIL_FAST_FLAGS_JSON", "{}"),
            &fast_flags_overrides, &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply crash-report fast-flags policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    if (!mocktail::runtime::MergeVrClientSettingsOverrides(
            vr_active, fast_flags_overrides,
            &fast_flags_overrides, &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply VR policy: " << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    if (setenv("MOCKTAIL_FAST_FLAGS_JSON", fast_flags_overrides.c_str(), 1) !=
        0) {
      std::cerr << "[FATAL] Cannot export crash-report fast-flags policy\n";
      return EXIT_FAILURE;
    }
    std::cout << "  [runtime] Roblox crash-report uploads disabled by "
                 "mandatory policy\n";
    const auto physics_worker_mode =
        runtime_config.config.performance().physics_worker_mode;
    const int physical_core_count =
        runtime_config.config.performance().physical_core_count;
    const int engine_worker_count =
        physics_worker_mode == mocktail::runtime::PhysicsWorkerMode::kThroughput
            ? mocktail::runtime::CalculateThroughputWorkerCount(
                  physical_core_count)
            : physical_core_count;
    if (physics_worker_mode == mocktail::runtime::PhysicsWorkerMode::kLatency) {
      std::cout << "  [runtime] physics worker mode=latency: Roblox-managed "
                   "worker pools, midphase batch=128\n";
    } else if (physics_worker_mode ==
               mocktail::runtime::PhysicsWorkerMode::kThroughput) {
      std::cout << "  [runtime] physics worker mode=throughput: "
                << engine_worker_count << " scheduler workers, async minimum="
                << std::min(engine_worker_count, 3) << ", midphase batch=128\n";
    }
    if ((runtime_config.config.performance().multithreaded_rendering ||
         physics_worker_mode ==
             mocktail::runtime::PhysicsWorkerMode::kThroughput) &&
        physics_worker_mode != mocktail::runtime::PhysicsWorkerMode::kLatency) {
      std::cout << "  [runtime] full multithreaded engine queues enabled: "
                << engine_worker_count << " scheduler workers, "
                << std::max(1, engine_worker_count / 2)
                << " occlusion workers\n";
    } else if (runtime_config.config.performance().multithreaded_rendering &&
               physics_worker_mode ==
                   mocktail::runtime::PhysicsWorkerMode::kLatency) {
      std::cout << "  [runtime] latency mode leaves scheduler/render worker "
                   "counts under Roblox client-settings control\n";
    }
  }
  const mocktail::runtime::FrameRatePolicy& active_frame_rate =
      vr_active ? runtime_config.config.vr_frame_rate()
                : runtime_config.config.frame_rate();
  if (active_frame_rate.mode ==
      mocktail::runtime::FrameRateLimitMode::kUnlimited) {
    std::cout << "  [runtime] " << (vr_active ? "vr " : "")
              << "frame-rate mode=unlimited scheduler_target="
              << mocktail::runtime::kMaximumSupportedRobloxSchedulerFps
              << " vsync=" << runtime_config.config.vsync_mode() << '\n';
  }

  const libc_shim::HostCaBundleResolution ca_bundle =
      libc_shim::ResolveHostCaBundle();
  if (ca_bundle.status == libc_shim::HostCaBundleStatus::kInvalidOverride) {
    std::cerr << "Invalid MOCKTAIL_CA_BUNDLE: expected a readable, non-empty "
                 "absolute regular file\n";
    return 2;
  }

  mocktail::runtime::RobloxFullscreenRuntimeBridge fullscreen_bridge;
  mocktail::audio::RobloxOutputDeviceBridge output_device_bridge;
  // Never destroyed: Shutdown() stops waiting after 2 s, and a guest thread
  // still inside a hook then keeps using this object until the process ends.
  static auto& vr_device_bridge = *new mocktail::vr::RobloxVrDeviceBridge;
  // Never destroyed, for the same reason: the hooks call into the backend.
  static auto& xr_backend = *new mocktail::vr::OpenXrBackend;
  struct DisarmOnExit {
    ~DisarmOnExit() { xr_backend.Disarm(); }
  } disarm_xr_backend_on_exit;
  {
    const mocktail::Status fullscreen_status =
        fullscreen_bridge.Install(compatibility.profile);
    if (!fullscreen_status.ok()) {
      std::cerr << "[FATAL] Cannot install fullscreen runtime bridge: "
                << fullscreen_status.message() << '\n';
      return EXIT_FAILURE;
    }
    if (compatibility.profile.fmod_output_device_bridge &&
        compatibility.profile.fmod_output_device_bridge->has_input_devices()) {
      std::string menu_settings;
      const char *settings =
          std::getenv("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON");
      if (!mocktail::runtime::MergeAudioDeviceMenuClientSettingsOverrides(
              settings ? settings : "{}", &menu_settings,
              &command_line_error) ||
          setenv("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON",
                 menu_settings.c_str(), 1) != 0) {
        std::cerr << "[FATAL] Cannot configure host audio device menu: "
                  << command_line_error << '\n';
        return EXIT_FAILURE;
      }
    }
    const mocktail::Status output_device_status =
        output_device_bridge.Install(compatibility.profile);
    if (!output_device_status.ok()) {
      std::cerr << "[FATAL] Cannot install Roblox output-device bridge: "
                << output_device_status.message() << '\n';
      return EXIT_FAILURE;
    }
    if (vr_active) {
      const mocktail::Status vr_device_status =
          vr_device_bridge.Install(compatibility.profile);
      if (!vr_device_status.ok()) {
        std::cerr << "[FATAL] Cannot install experimental Roblox VR device "
                     "bridge: "
                  << vr_device_status.message() << '\n';
        return EXIT_FAILURE;
      }
      if (mocktail::vr::ResolveVrBackendMode(true) ==
          mocktail::vr::VrBackendMode::kXrOutput) {
        // Fail closed and loudly when no OpenXR runtime is reachable; the
        // native-stereo diagnostic mode must be requested explicitly.
        const mocktail::Status xr_status =
            xr_backend.Arm(runtime_config.config.graphics_backend() ==
                                   mocktail::runtime::GraphicsBackend::kVulkan
                               ? mocktail::vr::VrGraphicsApi::kVulkan
                               : mocktail::vr::VrGraphicsApi::kOpenGles);
        if (!xr_status.ok()) {
          std::cerr
              << "[FATAL] Cannot arm the OpenXR backend for --vr: "
              << xr_status.message() << '\n'
              << "  Start WiVRn or SteamVR/ALVR, connect your headset, then "
                 "run mocktail -vr again.\n"
              << "  For a custom runtime set XR_RUNTIME_JSON to its manifest.\n"
              << "  Set MOCKTAIL_VR_BACKEND=native for the "
                 "native-stereo diagnostic mode without a runtime.\n";
          return EXIT_FAILURE;
        }
        // The in-headset keyboard follows Roblox's TextBox keyboard requests
        // and types through the same events as the desktop keyboard.
        mocktail::vr::VirtualKeyboardHost keyboard_host;
        keyboard_host.input_requested = [](void*) {
          return mocktail::window::TextInputRequested();
        };
        keyboard_host.commit_text = [](void*, const char* utf8) {
          mocktail::window::QueueVirtualTextInput(utf8);
        };
        keyboard_host.press_key = [](void*, std::uint32_t scancode,
                                     bool ctrl) {
          mocktail::window::QueueVirtualKeyPress(scancode, ctrl);
        };
        mocktail::vr::SetVirtualKeyboardHost(&keyboard_host);
        // The keyboard comes back where the player last dragged it.
        mocktail::vr::SetVirtualKeyboardStateFile(paths.state_root() /
                                                  "vr_keyboard.json");
        // TextBox text is drawn as a desktop window overlay that never reaches
        // the eye images; mirror it into the keyboard's text field.
        mocktail::runtime::SetRobloxTextDisplayMirror(
            {nullptr, [](void*,
                         const mocktail::runtime::RobloxTextDisplayUpdate&
                             update) {
               if (update.event ==
                   mocktail::runtime::RobloxTextDisplayEvent::kHide) {
                 mocktail::vr::ClearVirtualKeyboardText();
                 return;
               }
               mocktail::vr::SetVirtualKeyboardText(
                   update.utf8, update.utf8_size, update.cursor_utf16,
                   mocktail::runtime::IsRobloxPasswordTextInputType(
                       update.text_input_type));
             }});
      }
    }
  }

  mocktail::legacy::RuntimeDependencies dependencies;
  {
    auto http_client = std::make_shared<mocktail::services::CurlHttpClient>();
    mocktail::services::BrowserTrackerService browser_tracker(*http_client);
    std::filesystem::path tracker_cookie_file =
        paths.data_root() / "browser_tracker.cookie";
    bool tracker_cookie_owned = true;
    if (environment.HasNonEmpty("MOCKTAIL_COOKIE_FILE")) {
      tracker_cookie_file = environment.GetOr("MOCKTAIL_COOKIE_FILE", "");
      tracker_cookie_owned = false;
    }
    const mocktail::services::BrowserTrackerResult browser_tracker_result =
        browser_tracker.EnsureInitialized(app_storage_file, tracker_cookie_file,
                                          tracker_cookie_owned);
    if (!browser_tracker_result) {
      std::cerr << "  [runtime] BrowserTracker bootstrap skipped: "
                << browser_tracker_result.error;
      if (browser_tracker_result.http_status != 0) {
        std::cerr << " (HTTP " << browser_tracker_result.http_status << ')';
      }
      std::cerr << '\n';
    } else {
      std::cout << "  [runtime] BrowserTracker identity "
                << (browser_tracker_result.status ==
                            mocktail::services::BrowserTrackerStatus::kCreated
                        ? "initialized"
                        : "loaded")
                << " before engine startup\n";
    }
    mocktail::services::AuthService auth_service(*http_client);
    mocktail::services::ClientSettingsOptions flag_options =
        mocktail::services::ClientSettingsOptionsFromEnvironment(
            environment, paths.cache_root());
    // Declared before `flags`, whose thread reads it until it ends.
    std::atomic<bool> drop_flags{false};
    flag_options.cancel = &drop_flags;
    std::future<mocktail::services::ClientSettingsResult> flags;
    if (flag_options.fetch) {
      flags = std::async(std::launch::async, [http_client, &flag_options] {
        return mocktail::services::ClientSettingsService(*http_client)
            .Resolve(flag_options);
      });
    }
    const auto sign_in_started = std::chrono::steady_clock::now();
    mocktail::runtime::AuthRuntimeComposition composition =
        mocktail::runtime::ComposeAuthRuntime(environment, paths, auth_service,
                                              http_client);
    LogStartupStep("sign_in", sign_in_started);
    std::optional<mocktail::services::ClientSettingsResult> client_settings;
    if (flags.valid()) {
      // curl reads the environment, so the thread must end before any setenv.
      const auto flag_wait_started = std::chrono::steady_clock::now();
      if (mocktail::services::CancelLateClientSettings(
              flags, drop_flags, mocktail::services::kNightcapSettingsWait)) {
        std::cerr << "  [settings] Roblox settings download not back after "
                  << mocktail::services::kNightcapSettingsWait.count()
                  << " s; cancelling it\n";
      }
      client_settings = flags.get();
      LogStartupStep("flag_wait_after_sign_in", flag_wait_started);
    }
    if (!external_launch_request.has_value() &&
        command_line.options.window_mode !=
            mocktail::runtime::WindowMode::kHeadless) {
      PromptFirstLaunchSignIn(environment, paths, auth_service, http_client,
                              &composition);
    }
    composition.browser_tracker = browser_tracker_result.tracker_cookie;
    if (!composition) {
      std::cerr << "[FATAL] Typed Roblox authentication preflight failed: "
                << composition.error;
      if (composition.http_status != 0) {
        std::cerr << " (HTTP " << composition.http_status << ')';
      }
      std::cerr << '\n';
      return EXIT_FAILURE;
    }
    composition.jni_vm->SetPlatformIdentity(jnivm::PlatformIdentity{
        runtime_config.config.input_capabilities().touch_enabled,
        runtime_config.config.input_capabilities().mouse_enabled,
        runtime_config.config.input_capabilities().keyboard_enabled,
        runtime_config.config.device_profile().pc_hardware,
        std::string(runtime_config.config.device_profile().platform_name),
        std::string(runtime_config.config.device_profile().display_name),
        std::string(runtime_config.config.device_profile().manufacturer),
        std::string(runtime_config.config.device_profile().model),
        std::string(runtime_config.config.device_profile().brand),
        std::string(runtime_config.config.device_profile().device_code),
        std::string(runtime_config.config.device_profile().device_sku),
        std::string(runtime_config.config.device_profile().soc_model),
    });
    if (composition.rejected_credential_retired) {
      constexpr std::string_view kSignedOutMessage =
          "Your saved Roblox session is no longer valid. Sign in again to "
          "continue.";
      std::cout << "  [auth] saved Roblox session expired; continuing with "
                   "native sign-in\n";
      (void)mocktail::runtime::ShowWarningDialog(environment,
                                                 kSignedOutMessage);
    }
    if (composition.status ==
        mocktail::runtime::AuthRuntimeStatus::kAuthenticated) {
      if (setenv("MOCKTAIL_NATIVE_SET_USER_ID", "1", 1) != 0) {
        std::cerr << "[FATAL] Cannot enable authenticated NativeSettings "
                     "identity\n";
        return EXIT_FAILURE;
      }
      std::cout
          << "  [auth] typed Roblox identity resolved for production VM\n";
    } else {
      std::cout
          << "  [auth] explicit guest identity selected for production VM\n";
    }
    std::filesystem::path assets = paths.DefaultAssetPath();
    if (environment.HasNonEmpty("MOCKTAIL_ASSET_PATH")) {
      assets = environment.GetOr("MOCKTAIL_ASSET_PATH", "");
    }
    {
      const std::filesystem::path patch_configs = assets / "configs";
      ota_patches = {{"UniversalAppPatch", patch_configs /
                                               "UniversalAppPatchConfig/"
                                               "UniversalAppPatchConfig.json"},
                     {"InExperiencePatch", patch_configs /
                                               "InExperiencePatchConfig/"
                                               "InExperiencePatchConfig.json"}};
      const mocktail::runtime::OtaPatchSeedResult ota_seed =
          mocktail::runtime::SeedDownloadedOtaPatchConfigs(
              app_storage_file, OtaPatchBackupDirectory(app_storage_file),
              ota_patches);
      if (!ota_seed) {
        std::cerr << "  [runtime] OTA patch configs not seeded: "
                  << ota_seed.error << '\n';
      } else if (ota_seed.seeded_count > 0) {
        std::cout << "  [runtime] OTA patch configs seeded="
                  << ota_seed.seeded_count << '\n';
      }
    }
    if (runtime_config.config.desktop_playability()) {
      const std::filesystem::path default_app_policy =
          assets / "guac/defaultConfigs/GuacDefaultPolicy-GlobalDist.json";
      const std::int64_t app_policy_user_id =
          composition.status ==
                  mocktail::runtime::AuthRuntimeStatus::kAuthenticated
              ? composition.account_identity.user_id
              : -1;
      const mocktail::runtime::DesktopAppPolicyResult desktop_policy =
          mocktail::runtime::ApplyDesktopAppPolicy(
              app_storage_file, default_app_policy, app_policy_user_id,
              runtime_config.config.theme_mode());
      if (!desktop_policy) {
        std::cerr << "[FATAL] Desktop Roblox app-policy failed: "
                  << desktop_policy.error << '\n';
        return EXIT_FAILURE;
      }
      std::string desktop_client_settings;
      const std::string user_client_settings =
          environment.GetOr("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON", "{}");
      if (!mocktail::runtime::MergeDesktopAppPolicyClientSettingsOverride(
              desktop_policy.policy_json, user_client_settings,
              &desktop_client_settings, &command_line_error)) {
        std::cerr << "[FATAL] Cannot activate desktop Roblox app-policy: "
                  << command_line_error << '\n';
        return EXIT_FAILURE;
      }
      if (setenv("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON",
                 desktop_client_settings.c_str(), 1) != 0) {
        std::cerr << "[FATAL] Cannot export desktop Roblox app-policy\n";
        return EXIT_FAILURE;
      }
      std::cout << "  [runtime] desktop app-policy ready: normalized="
                << desktop_policy.normalized_policy_count
                << " updated=" << (desktop_policy.updated ? 1 : 0)
                << " runtime_override=1\n";
    }
    if (vr_active) {
      std::string vr_client_settings;
      std::string vr_fast_flags;
      if (!mocktail::runtime::MergeVrAppPolicyClientSettingsOverrides(
              vr_active, runtime_config.config.vr_spatial_toolbar(),
              environment.GetOr("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON", "{}"),
              environment.GetOr("MOCKTAIL_FAST_FLAGS_JSON", "{}"),
              &vr_client_settings, &vr_fast_flags, &command_line_error)) {
        std::cerr << "[FATAL] Cannot apply VR app-policy: "
                  << command_line_error << '\n';
        return EXIT_FAILURE;
      }
      if (setenv("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON",
                 vr_client_settings.c_str(), 1) != 0 ||
          setenv("MOCKTAIL_FAST_FLAGS_JSON", vr_fast_flags.c_str(), 1) != 0) {
        std::cerr << "[FATAL] Cannot export VR app-policy\n";
        return EXIT_FAILURE;
      }
      std::cout << "  [vr] app-policy idle render throttling disabled\n";
    }
    auto android_window_context =
        std::make_shared<AndroidWindowBridgeContext>();
    jnivm::AndroidWindowCallbacks android_window_callbacks;
    android_window_callbacks.set_flags = &QueueAndroidWindowFlags;
    composition.jni_vm->SetAndroidWindowCallbacks(
        std::move(android_window_context), android_window_callbacks);
    g_account_cookie_file = paths.cookie_file();
    g_app_storage_file = app_storage_file;
    std::cout << "  [auth] account blob at startup length="
              << mocktail::runtime::ReadRobloxAccountBlob(g_app_storage_file)
                     .size()
              << '\n';
    composition.clear_web_view_cookie =
        environment.Get(kSignedOutRestartVariable) == "1";
    composition.jni_vm->SetRobloxAccountSwitchHandler(
        composition.jni_vm.get(), &RequestAccountSwitchRestart);
    const mocktail::Status audio_status =
        mocktail::audio::InstallFmodJniAudioBridge(composition.jni_vm.get());
    if (!audio_status.ok()) {
      std::cerr << "[FATAL] Typed FMOD Java audio composition failed: "
                << audio_status.message() << '\n';
      return EXIT_FAILURE;
    }
    const mocktail::Status voice_status =
        mocktail::audio::InstallWebRtcJniAudioBridge(
            composition.jni_vm.get());
    if (!voice_status.ok()) {
      (void)mocktail::audio::ShutdownFmodJniAudioBridge(
          composition.jni_vm.get());
      std::cerr << "[FATAL] WebRTC voice audio composition failed: "
                << voice_status.message() << '\n';
      return EXIT_FAILURE;
    }
    dependencies = mocktail::legacy::RuntimeDependencies(
        std::move(composition), &ShutdownPlatformBridges);
    if (client_settings.has_value()) {
      dependencies.set_client_settings(std::move(*client_settings));
    }
  }
  const bool launched_for_join = external_launch_request.has_value();
  if (!isolated_canary) {
    // Listen only after re-exec, preflight, and bridge setup, so an ACK cannot
    // precede a known startup failure. Isolated canaries expose no endpoint.
    mocktail::runtime::SetShowLocationHandler(
        &mocktail::runtime::ServerInfoOverlay::ShowLocationAgain);
    mocktail::Status broker_status =
        mocktail::runtime::ExternalLaunchBroker::StartOwnerAfterLockAcquired(
            broker_options, &external_launch_broker.broker(),
            external_launch_request.has_value() ? &*external_launch_request
                                                : nullptr);
    if (broker_status.ok()) external_launch_request.reset();
    if (broker_status.ok()) {
      broker_status = mocktail::runtime::InstallActiveExternalLaunchBroker(
          external_launch_broker.broker());
    }
    if (!broker_status.ok()) {
      std::cerr << "[FATAL] Cannot activate website launch bridge: "
                << broker_status.message() << '\n';
      return EXIT_FAILURE;
    }
    UpdateAppImageMenu(environment, paths);
  }
  failure_dialog.SetMessage("Roblox closed unexpectedly.");
  mocktail::runtime::LogProcessDiagnostics(
      mocktail::runtime::ProcessDiagnosticStage::kNativeRuntime);
  OtaPatchRestartWatch ota_restart_watch;
  if (!isolated_canary && !launched_for_join && !ota_patches.empty() &&
      environment.Get(kOtaRestartedVariable) != "1" &&
      mocktail::runtime::CountUnrecordedOtaPatches(
          app_storage_file, OtaPatchBackupDirectory(app_storage_file),
          ota_patches) == 0) {
    ota_restart_watch.Start(app_storage_file, ota_patches, ForgetLauncherLink);
  } else {
    ForgetLauncherLink();
  }
  dependencies.set_overlay_baseline(overlay_baseline);
  dependencies.set_live_config(
      std::make_unique<mocktail::runtime::LiveConfigReloader>(
          paths.config_file(), unexported, runtime_config.config,
          overlay_baseline.written),
      &memory_limit_watchdog);
  int runtime_status =
      mocktail::legacy::Run(command_line.options, std::move(dependencies));
  ota_restart_watch.Stop();
  background_update.Stop();
  mocktail::runtime::LogProcessDiagnostics(
      mocktail::runtime::ProcessDiagnosticStage::kShutdown);
  std::cerr << "[diagnostic] native runtime exit_status=" << runtime_status
            << '\n';
  const mocktail::Status launch_broker_shutdown_status =
      external_launch_broker.Shutdown();
  if (!launch_broker_shutdown_status.ok()) {
    std::cerr << "  [launch] website bridge shutdown failed: "
              << launch_broker_shutdown_status.message() << '\n';
    runtime_status = EXIT_FAILURE;
  }
  if (dependencies.jni_vm() != nullptr)
    dependencies.jni_vm()->ClearRobloxCredentialSink();
  if (runtime_status != EXIT_SUCCESS) {
    failure_dialog.SetMessage("Roblox stopped with error code " +
                              std::to_string(runtime_status) + ".");
  }
  support_bundle_guard.SetExitCode(runtime_status);
  xr_backend.Disarm();
  vr_device_bridge.Shutdown();
  output_device_bridge.Shutdown();
  fullscreen_bridge.Shutdown();
  memory_limit_watchdog.Stop();
  const mocktail::Status game_mode_stop_status = game_mode_session.Stop();
  if (!game_mode_stop_status.ok()) {
    std::cerr << "  [gamemode] release failed: "
              << game_mode_stop_status.message() << '\n';
  }
  if (runtime_status == EXIT_SUCCESS) {
    failure_dialog.MarkSuccessful();
    support_bundle_guard.Disarm();
    const bool restart =
        ota_restart_watch.restart_requested() || g_account_switch_restart;
    instance_lock->WriteState(
        restart ? mocktail::runtime::kNightcapInstanceRestarting
                : mocktail::runtime::kNightcapInstanceClosed);
    if (restart) {
      session_log = mocktail::runtime::SessionLog();
      RestartNightcap(ota_restart_watch.restart_requested());
    }
    // Guest atexit handlers target workers that cannot be joined. Host
    // shutdown is already complete here, so do not re-enter guest teardown.
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(EXIT_SUCCESS);
  }
  failure_dialog = mocktail::runtime::FailureDialogMonitor();
  support_bundle_guard.Finish();
  std::cout.flush();
  std::cerr.flush();
  std::_Exit(runtime_status);
}
