# Modified by vii from komaruworld/mocktail. See README "About this fork".
# Copyright 2026 Mocktail Project Authors
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0

cmake_minimum_required(VERSION 3.20)
project(Mocktail
  VERSION 0.7.0
  DESCRIPTION "Android Roblox compatibility runtime for Linux"
  LANGUAGES CXX
)

include(GNUInstallDirs)
find_package(Threads REQUIRED)

set(MOCKTAIL_BUILD_GIT_COMMIT "unknown")
set(MOCKTAIL_BUILD_GIT_DIRTY "unknown")
# Commits since the latest release tag; stays unknown without tags, as in a shallow clone.
set(MOCKTAIL_BUILD_REVISION "unknown")
find_package(Git QUIET)
if(Git_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    RESULT_VARIABLE MOCKTAIL_GIT_REV_PARSE_RESULT
    OUTPUT_VARIABLE MOCKTAIL_GIT_REV_PARSE_OUTPUT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  if(MOCKTAIL_GIT_REV_PARSE_RESULT EQUAL 0 AND
     MOCKTAIL_GIT_REV_PARSE_OUTPUT MATCHES "^[0-9a-fA-F]+$")
    string(TOLOWER "${MOCKTAIL_GIT_REV_PARSE_OUTPUT}"
      MOCKTAIL_BUILD_GIT_COMMIT)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" describe --tags --long --match "v[0-9]*"
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
      RESULT_VARIABLE MOCKTAIL_GIT_DESCRIBE_RESULT
      OUTPUT_VARIABLE MOCKTAIL_GIT_DESCRIBE_OUTPUT
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if(MOCKTAIL_GIT_DESCRIBE_RESULT EQUAL 0 AND
       MOCKTAIL_GIT_DESCRIBE_OUTPUT MATCHES "-([0-9]+)-g[0-9a-f]+$")
      set(MOCKTAIL_BUILD_REVISION "${CMAKE_MATCH_1}")
    endif()
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=normal
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
      RESULT_VARIABLE MOCKTAIL_GIT_STATUS_RESULT
      OUTPUT_VARIABLE MOCKTAIL_GIT_STATUS_OUTPUT
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if(MOCKTAIL_GIT_STATUS_RESULT EQUAL 0)
      if(MOCKTAIL_GIT_STATUS_OUTPUT STREQUAL "")
        set(MOCKTAIL_BUILD_GIT_DIRTY "false")
      else()
        set(MOCKTAIL_BUILD_GIT_DIRTY "true")
      endif()
    endif()
  endif()
endif()

set(MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST
  "${CMAKE_SOURCE_DIR}/config/roblox_compatibility.json"
  CACHE FILEPATH
  "Fallback compatibility manifest used outside an installed runtime"
)
set(MOCKTAIL_DEFAULT_SIGNING_TRUST_MANIFEST
  "${CMAKE_SOURCE_DIR}/config/roblox_signing_certificates.json"
  CACHE FILEPATH
  "Fallback signing trust manifest used outside an installed runtime"
)
set(MOCKTAIL_DISCORD_APPLICATION_ID "1549428231927500843" CACHE STRING
  "Discord application ID baked into Mocktail Rich Presence releases"
)
string(LENGTH "${MOCKTAIL_DISCORD_APPLICATION_ID}"
  MOCKTAIL_DISCORD_APPLICATION_ID_LENGTH)
if(NOT MOCKTAIL_DISCORD_APPLICATION_ID STREQUAL "" AND
   (NOT MOCKTAIL_DISCORD_APPLICATION_ID MATCHES "^[0-9]+$" OR
    MOCKTAIL_DISCORD_APPLICATION_ID_LENGTH LESS 17 OR
    MOCKTAIL_DISCORD_APPLICATION_ID_LENGTH GREATER 20))
  message(FATAL_ERROR
    "MOCKTAIL_DISCORD_APPLICATION_ID must be empty or a Discord snowflake")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Per target, so vendored code keeps its own exception and warning flags.
add_library(mocktail_compile_options INTERFACE)
target_compile_options(mocktail_compile_options INTERFACE
  "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Wno-unused-parameter;-fno-exceptions;-g>"
)

function(mocktail_apply_compile_options target_name)
  target_link_libraries(${target_name} PRIVATE mocktail_compile_options)
endfunction()

add_subdirectory(third_party/mcpelauncher-linker)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(linker PRIVATE -w)
endif()

set(VULKAN_HEADERS_ENABLE_TESTS OFF CACHE BOOL
  "Build Khronos Vulkan-Headers tests" FORCE)
set(VULKAN_HEADERS_ENABLE_INSTALL OFF CACHE BOOL
  "Install vendored Vulkan-Headers" FORCE)
add_subdirectory(third_party/Vulkan-Headers EXCLUDE_FROM_ALL)

include(${CMAKE_SOURCE_DIR}/cmake/MocktailVR.cmake)

include(CTest)
if(BUILD_TESTING)
  # Package builds disable tests and do not fetch Google Test.
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.14.0
  )
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
endif()

find_package(OpenSSL REQUIRED)

include(${CMAKE_SOURCE_DIR}/cmake/MocktailPlatformGraphics.cmake)
foreach(foundation_target IN ITEMS
    mocktail_platform_sdl
    mocktail_graphics_foundation
    mocktail_sdl_vulkan_wsi)
  mocktail_apply_compile_options(${foundation_target})
endforeach()
foreach(graphics_test_target IN ITEMS
    bionic_egl_bridge_test
    platform_graphics_foundation_test)
  if(TARGET ${graphics_test_target})
    mocktail_apply_compile_options(${graphics_test_target})
  endif()
endforeach()

include(${CMAKE_SOURCE_DIR}/cmake/MocktailAudio.cmake)
foreach(audio_target IN ITEMS
    mocktail_audio_core
    mocktail_audio_sdl
    mocktail_audio_fmod_java_runtime
    mocktail_fmod_jni_audio_bridge
    mocktail_audio_opensl_adapter
    mocktail_opensles)
  mocktail_apply_compile_options(${audio_target})
endforeach()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND
   CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 16)
  # GCC 16 reports a false array-bounds warning in this translation unit.
  target_compile_options(mocktail_audio_opensl_adapter PRIVATE
    -Wno-array-bounds
  )
endif()
if(TARGET audio_foundation_test)
  mocktail_apply_compile_options(audio_foundation_test)
endif()
if(TARGET opensl_playback_runtime_test)
  mocktail_apply_compile_options(opensl_playback_runtime_test)
endif()
if(TARGET fmod_java_audio_runtime_test)
  mocktail_apply_compile_options(fmod_java_audio_runtime_test)
endif()
if(TARGET fmod_jni_audio_bridge_test)
  mocktail_apply_compile_options(fmod_jni_audio_bridge_test)
endif()

include(${CMAKE_SOURCE_DIR}/cmake/MocktailElfCompatibility.cmake)

# Bionic stdio symbols must exist before the linker target.
add_library(mocktail_bionic_stdio_runtime STATIC
  src/compat/bionic_stdio_runtime.cc
)
add_library(Mocktail::BionicStdio ALIAS mocktail_bionic_stdio_runtime)
target_include_directories(mocktail_bionic_stdio_runtime PUBLIC include)
mocktail_apply_compile_options(mocktail_bionic_stdio_runtime)

find_package(CURL REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBYAML REQUIRED IMPORTED_TARGET yaml-0.1)
pkg_check_modules(MINIZIP REQUIRED IMPORTED_TARGET minizip)
pkg_check_modules(CAPSTONE REQUIRED IMPORTED_TARGET capstone)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(LIBPNG REQUIRED IMPORTED_TARGET libpng)
pkg_check_modules(LIBSECRET QUIET IMPORTED_TARGET libsecret-1)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
pkg_check_modules(LIBADWAITA REQUIRED IMPORTED_TARGET "libadwaita-1>=1.6")
pkg_check_modules(WEBKITGTK6 REQUIRED IMPORTED_TARGET webkitgtk-6.0)

add_library(mocktail_update STATIC
  src/update/android_manifest.cc
  src/update/apk_bundle.cc
  src/update/apk_provider.cc
  src/update/apk_signature.cc
  src/update/apkpure_provider.cc
  src/update/background_update_process.cc
  src/update/candidate_approval.cc
  src/update/compatibility_catalog.cc
  src/update/file_lock.cc
  src/update/http_download.cc
  src/update/host_abi_deriver.cc
  src/update/nightcap_install_method.cc
  src/update/nightcap_release.cc
  src/update/nightcap_self_update.cc
  src/update/payload_integrity.cc
  src/update/payload_store.cc
  src/update/pinned_apk_provider.cc
  src/update/readiness_canary.cc
  src/update/roblox_library_origin.cc
  src/update/roblox_update_offer.cc
  src/update/state_file.cc
  src/update/unsafe_latest_runner.cc
  src/update/update_config.cc
  src/update/update_coordinator.cc
  src/update/zip_archive.cc
)
add_library(Mocktail::Update ALIAS mocktail_update)
target_include_directories(mocktail_update PUBLIC include)
target_link_libraries(mocktail_update PUBLIC
  Mocktail::Compat
  CURL::libcurl
  OpenSSL::Crypto
  PkgConfig::LIBYAML
  PkgConfig::MINIZIP
  PkgConfig::CAPSTONE
  nlohmann_json::nlohmann_json
  Threads::Threads
)
mocktail_apply_compile_options(mocktail_update)

# Built in, not read at run time, where a file or variable could add a
# certificate.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/config/roblox_signing_certificates.json")
file(READ "${PROJECT_SOURCE_DIR}/config/roblox_signing_certificates.json"
  _nightcap_signing_json)
string(JSON _nightcap_certificate_count LENGTH "${_nightcap_signing_json}"
  trusted_sha256)
if(_nightcap_certificate_count EQUAL 0)
  message(FATAL_ERROR "roblox_signing_certificates.json trusts no certificate")
endif()
math(EXPR _nightcap_last_certificate "${_nightcap_certificate_count} - 1")
set(_nightcap_certificates "")
foreach(_nightcap_index RANGE ${_nightcap_last_certificate})
  string(JSON _nightcap_certificate GET "${_nightcap_signing_json}"
    trusted_sha256 ${_nightcap_index})
  if(NOT _nightcap_certificate MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "bad certificate digest: ${_nightcap_certificate}")
  endif()
  list(APPEND _nightcap_certificates "${_nightcap_certificate}")
endforeach()
list(JOIN _nightcap_certificates "," _nightcap_certificates)
set_property(SOURCE src/update/roblox_library_origin.cc APPEND PROPERTY
  COMPILE_DEFINITIONS
  "NIGHTCAP_ROBLOX_SIGNING_CERTIFICATES=\"${_nightcap_certificates}\"")

set(MOCKTAIL_RELEASE_KEY
  "${PROJECT_SOURCE_DIR}/packaging/release/nightcap-release.pub" CACHE FILEPATH
  "Ed25519 public key (PEM) that signs each release's SHA256SUMS; without it Nightcap cannot update itself")
set(_nightcap_release_key "")
if(EXISTS "${MOCKTAIL_RELEASE_KEY}")
  file(READ "${MOCKTAIL_RELEASE_KEY}" _nightcap_release_key)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${MOCKTAIL_RELEASE_KEY}")
else()
  message(STATUS "Nightcap: no release key at ${MOCKTAIL_RELEASE_KEY}; Nightcap updates are off in this build")
endif()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/nightcap_release_key.h"
  CONTENT "#pragma once\ninline constexpr char kNightcapReleasePublicKey[] = R\"key(@_nightcap_release_key@)key\";\n"
  @ONLY)

add_executable(mocktail_updater src/update/main.cc)
target_link_libraries(mocktail_updater PRIVATE Mocktail::Update)
target_include_directories(mocktail_updater PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(mocktail_updater PRIVATE
  "MOCKTAIL_PROJECT_VERSION=\"${PROJECT_VERSION}\""
  "MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST=\"${MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST}\""
  "MOCKTAIL_DEFAULT_SIGNING_TRUST_MANIFEST=\"${MOCKTAIL_DEFAULT_SIGNING_TRUST_MANIFEST}\""
)
mocktail_apply_compile_options(mocktail_updater)

add_library(mocktail_legacy_jnivm STATIC
  src/jnivm/jnivm.cc
  src/jnivm/jni_references.cc
  src/jnivm/jni_fields.cc
  src/jnivm/jni_strings.cc
  src/jnivm/jni_method_names.cc
)
add_library(Mocktail::LegacyJni ALIAS mocktail_legacy_jnivm)
target_include_directories(mocktail_legacy_jnivm PUBLIC include)
mocktail_apply_compile_options(mocktail_legacy_jnivm)
# A JDK is not required for these ABI-only headers.
set(MOCKTAIL_JNI_INCLUDE_DIRS
  ${CMAKE_SOURCE_DIR}/third_party/jni/include
)
target_include_directories(mocktail_legacy_jnivm PUBLIC
  ${MOCKTAIL_JNI_INCLUDE_DIRS}
)

add_library(mocktail_runtime STATIC
  src/runtime/command_line.cc
  src/runtime/crash_report_policy.cc
  src/runtime/discord_rpc.cc
  src/runtime/https_json.cc
  src/runtime/place_cache.cc
  src/runtime/place_metadata.cc
  src/runtime/roblox_share_link.cc
  src/runtime/roblox_universe.cc
  src/runtime/linuxulator_alsa.cc
  src/runtime/linuxulator_home.cc
  src/runtime/device_profile.cc
  src/runtime/engine_pump_rest.cc
  src/runtime/environment.cc
  src/runtime/external_launch_broker.cc
  src/runtime/frame_rate_policy.cc
  src/runtime/ca_bundle_client_settings.cc
  src/runtime/roblox_cache.cc
  src/runtime/android_device_id.cc
  src/runtime/game_mode.cc
  src/runtime/game_session_coordinator.cc
  src/runtime/graphics_launch_policy.cc
  src/runtime/http_client_policy.cc
  src/runtime/luau_codegen_switch.cc
  src/runtime/memory_limit.cc
  src/runtime/owned_pthread.cc
  src/runtime/performance_policy.cc
  src/runtime/json_file.cc
  src/runtime/platform_cache_migration.cc
  src/runtime/roblox_desktop_app_policy.cc
  src/runtime/roblox_app_lifecycle.cc
  src/runtime/roblox_browser_service_bridge.cc
  src/runtime/roblox_capability_resolver.cc
  src/runtime/roblox_experience_launch_bridge.cc
  src/runtime/roblox_launch_uri.cc
  src/runtime/roblox_presence_resolver.cc
  src/runtime/roblox_cookie_store.cc
  src/runtime/roblox_game_session_native_adapter.cc
  src/runtime/desktop_notification.cc
  src/runtime/appimage_menu_entry.cc
  src/runtime/roblox_store_purchase.cc
  src/runtime/roblox_web_view_bridge.cc
  src/runtime/roblox_permissions_bridge.cc
  src/runtime/roblox_account_bridge.cc
  src/runtime/roblox_app_storage.cc
  src/runtime/roblox_cookie_jar.cc
  src/runtime/roblox_message_bus_request_bridge.cc
  src/runtime/roblox_call_protocol_bridge.cc
  src/runtime/roblox_haptic_protocol_bridge.cc
  src/runtime/payload_update_preflight.cc
  src/runtime/process_launch_policy.cc
  src/runtime/process_diagnostics.cc
  src/runtime/asset_overlay_names.cc
  src/runtime/custom_font.cc
  src/runtime/roblox_code_patch.cc
  src/runtime/roblox_cursor_hook.cc
  src/runtime/roblox_http_failure_body_hook.cc
  src/platform/log_redaction.cc
  src/runtime/roblox_mouse_behavior_query.cc
  src/runtime/runtime_config.cc
  src/runtime/runtime_config_bootstrap.cc
  src/runtime/runtime_config_editor.cc
  src/runtime/runtime_config_store.cc
  src/runtime/runtime_config_file.cc
  src/runtime/runtime_paths.cc
  src/runtime/running_instance.cc
  src/runtime/server_info.cc
  src/runtime/server_locations.cc
  src/runtime/server_history.cc
  src/runtime/launcher.cc
  src/runtime/live_config.cc
  src/runtime/session_log.cc
  src/runtime/single_instance_lock.cc
  src/runtime/launch_program.cc
  src/runtime/startup_state_machine.cc
  src/runtime/supported_launch_policy.cc
  src/runtime/support_bundle.cc
  src/runtime/system_proxy.cc
  src/runtime/texture_memory_policy.cc
  src/runtime/device_memory_profile.cc
)
add_library(Mocktail::Runtime ALIAS mocktail_runtime)
target_include_directories(mocktail_runtime PUBLIC include)
target_include_directories(mocktail_runtime PUBLIC
  ${MOCKTAIL_JNI_INCLUDE_DIRS}
)
target_compile_definitions(mocktail_runtime PRIVATE
  "MOCKTAIL_DISCORD_APPLICATION_ID=\"${MOCKTAIL_DISCORD_APPLICATION_ID}\""
  "MOCKTAIL_INSTALL_LIBDIR=\"${CMAKE_INSTALL_LIBDIR}\""
)
set_property(SOURCE src/runtime/session_log.cc APPEND PROPERTY
  COMPILE_DEFINITIONS
  "MOCKTAIL_PROJECT_VERSION=\"${PROJECT_VERSION}\""
  "MOCKTAIL_BUILD_GIT_COMMIT=\"${MOCKTAIL_BUILD_GIT_COMMIT}\""
  "MOCKTAIL_BUILD_REVISION=\"${MOCKTAIL_BUILD_REVISION}\""
  "MOCKTAIL_BUILD_GIT_DIRTY=\"${MOCKTAIL_BUILD_GIT_DIRTY}\""
  "MOCKTAIL_BUILD_TYPE=\"$<CONFIG>\""
  "MOCKTAIL_BUILD_COMPILER_ID=\"${CMAKE_CXX_COMPILER_ID}\""
  "MOCKTAIL_BUILD_COMPILER_VERSION=\"${CMAKE_CXX_COMPILER_VERSION}\""
  "MOCKTAIL_BUILD_TARGET_SYSTEM=\"${CMAKE_SYSTEM_NAME}\""
  "MOCKTAIL_BUILD_TARGET_PROCESSOR=\"${CMAKE_SYSTEM_PROCESSOR}\""
)
mocktail_apply_compile_options(mocktail_runtime)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND
   CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 16)
  # GCC 16 reports a false array-bounds warning in nlohmann::json::dump().
  set_property(SOURCE src/runtime/roblox_launch_uri.cc APPEND PROPERTY
    COMPILE_OPTIONS -Wno-array-bounds
  )
endif()
target_link_libraries(mocktail_runtime PUBLIC Threads::Threads)
target_link_libraries(mocktail_runtime PRIVATE
  Vulkan::Headers
  OpenSSL::Crypto
  CURL::libcurl
  nlohmann_json::nlohmann_json
  PkgConfig::GIO
  PkgConfig::LIBYAML
  PkgConfig::LIBPNG
  ${CMAKE_DL_LIBS}
)

# Keep GTK out of the process that loads Android libraries.
add_library(mocktail_failure_dialog_runtime STATIC
  src/runtime/failure_dialog.cc
  src/runtime/failure_reason.cc
  src/runtime/helper_program.cc
  src/runtime/settings_launcher.cc
)
add_library(Mocktail::FailureDialog ALIAS mocktail_failure_dialog_runtime)
target_include_directories(mocktail_failure_dialog_runtime PUBLIC include)
target_compile_definitions(mocktail_failure_dialog_runtime PRIVATE
  "MOCKTAIL_INSTALL_LIBDIR=\"${CMAKE_INSTALL_LIBDIR}\""
)
mocktail_apply_compile_options(mocktail_failure_dialog_runtime)

add_executable(mocktail_failure_dialog
  src/ui/mocktail_failure_dialog.cc
)
target_include_directories(mocktail_failure_dialog PRIVATE include)
target_link_libraries(mocktail_failure_dialog PRIVATE
  mocktail_failure_dialog_runtime
  PkgConfig::LIBADWAITA
)
mocktail_apply_compile_options(mocktail_failure_dialog)

# QuickJS-ng's release amalgamation. Built without QJS_BUILD_LIBC, so the
# engine has no file, network, process or environment code at all.
enable_language(C)
add_library(qjs STATIC third_party/quickjs-ng/quickjs-amalgam.c)
set_target_properties(qjs PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_include_directories(qjs SYSTEM PUBLIC third_party/quickjs-ng)
target_compile_options(qjs PRIVATE -w)
find_package(Threads REQUIRED)
target_link_libraries(qjs PUBLIC Threads::Threads m)

# Shared with Nightcap Mac, so it uses only the standard library and
# nlohmann_json.
add_library(nightcap_plugin_core STATIC
  src/plugins/core/capability.cc
  src/plugins/core/files.cc
  src/plugins/core/launch_layers.cc
  src/plugins/core/manifest.cc
  src/plugins/core/panel.cc
  src/plugins/core/panel_render.cc
  src/plugins/core/prefs.cc
  src/plugins/core/state_store.cc
  src/plugins/core/wire.cc
)
add_library(Nightcap::PluginCore ALIAS nightcap_plugin_core)
target_include_directories(nightcap_plugin_core PUBLIC include PRIVATE src)
target_link_libraries(nightcap_plugin_core PUBLIC nlohmann_json::nlohmann_json)
mocktail_apply_compile_options(nightcap_plugin_core)

add_library(nightcap_plugin_host STATIC
  src/plugins/host/fetch.cc
  src/plugins/host/host.cc
  src/plugins/host/launch.cc
  src/plugins/host/plugin_files.cc
)
add_library(Nightcap::PluginHost ALIAS nightcap_plugin_host)
target_include_directories(nightcap_plugin_host PRIVATE src)
target_link_libraries(nightcap_plugin_host PUBLIC Nightcap::PluginCore
  Threads::Threads PRIVATE CURL::libcurl)
mocktail_apply_compile_options(nightcap_plugin_host)

add_executable(nightcap_plugins
  src/plugins/helper/lockdown.cc
  src/plugins/helper/main.cc
  src/plugins/helper/runner.cc
  src/plugins/helper/sdk_source.cc
)
target_include_directories(nightcap_plugins PRIVATE src)
target_link_libraries(nightcap_plugins PRIVATE Nightcap::PluginCore qjs)
mocktail_apply_compile_options(nightcap_plugins)

# "New plugin…" writes the TypeScript starter from these copies, so no install
# rule has to ship docs/.
set(NIGHTCAP_STARTER_DIR "${CMAKE_SOURCE_DIR}/docs/plugins/examples/typescript-starter")
set(_nightcap_starter_cc "#include \"ui/plugin_starter.h\"\n\nnamespace mocktail {\nnamespace ui {\n\nconst std::vector<StarterFile>& PluginStarterFiles() {\n  static const std::vector<StarterFile> files = {\n")
foreach(_starter_file plugin.json main.ts main.js nightcap-plugin.d.ts tsconfig.json README.md)
  file(READ "${NIGHTCAP_STARTER_DIR}/${_starter_file}" _starter_contents)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
               "${NIGHTCAP_STARTER_DIR}/${_starter_file}")
  string(APPEND _nightcap_starter_cc
         "      {\"${_starter_file}\", R\"nightcap_starter(${_starter_contents})nightcap_starter\"},\n")
endforeach()
string(APPEND _nightcap_starter_cc "  };\n  return files;\n}\n\n}\n}\n")
file(WRITE "${CMAKE_BINARY_DIR}/generated/plugin_starter.cc.in" "${_nightcap_starter_cc}")
configure_file("${CMAKE_BINARY_DIR}/generated/plugin_starter.cc.in"
               "${CMAKE_BINARY_DIR}/generated/plugin_starter.cc" COPYONLY)

add_library(mocktail_settings_model STATIC
  src/ui/cursor_slots.cc
  src/ui/fflag_presets.cc
  src/ui/launcher_model.cc
  src/ui/link_handler.cc
  src/ui/plugins_page_model.cc
  "${CMAKE_BINARY_DIR}/generated/plugin_starter.cc"
  src/ui/settings_model.cc
  src/ui/slot_files.cc
  src/ui/sound_slots.cc
)
add_library(Mocktail::SettingsModel ALIAS mocktail_settings_model)
target_include_directories(mocktail_settings_model PUBLIC include)
target_link_libraries(mocktail_settings_model PUBLIC
  Mocktail::Runtime
  Mocktail::Update
  Nightcap::PluginCore
  mocktail_services
  nightcap_vr_manifests
  PRIVATE PkgConfig::GIO
)
mocktail_apply_compile_options(mocktail_settings_model)

add_executable(mocktail_settings
  src/ui/fflag_editor.cc
  src/ui/launcher_pages.cc
  src/ui/mocktail_settings.cc
  src/ui/plugins_page.cc
)
include(${CMAKE_SOURCE_DIR}/cmake/NightcapIcons.cmake)
add_dependencies(mocktail_settings nightcap_icon_resource)
target_include_directories(mocktail_settings PRIVATE
  ${MOCKTAIL_PLATFORM_GENERATED_INCLUDE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_compile_definitions(mocktail_settings PRIVATE
  "MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST=\"${MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST}\""
)
target_link_libraries(mocktail_settings PRIVATE
  Mocktail::SettingsModel
  PkgConfig::LIBADWAITA
  PkgConfig::FONTCONFIG
  SDL3::SDL3
)
mocktail_apply_compile_options(mocktail_settings)

add_executable(mocktail_cookie_helper src/runtime/mocktail_cookie_helper.cc)
if(LIBSECRET_FOUND)
  target_link_libraries(mocktail_cookie_helper PRIVATE PkgConfig::LIBSECRET)
  target_compile_definitions(mocktail_cookie_helper PRIVATE MOCKTAIL_HAVE_LIBSECRET=1)
else()
  message(WARNING "libsecret-1 headers missing: Roblox cookies will use private plaintext files")
endif()
mocktail_apply_compile_options(mocktail_cookie_helper)

add_library(mocktail_services STATIC
  src/services/http_client.cc
  src/services/auth_service.cc
  src/services/browser_tracker_service.cc
  src/services/client_settings_service.cc
  src/services/cursor_picture_source.cc
)
add_library(Mocktail::Services ALIAS mocktail_services)
target_include_directories(mocktail_services PUBLIC include)
target_link_libraries(mocktail_services PUBLIC
  mocktail_runtime
  CURL::libcurl
  nlohmann_json::nlohmann_json
)
mocktail_apply_compile_options(mocktail_services)

add_library(mocktail_webview_launcher STATIC
  src/runtime/webview_helper_launcher.cc
)
add_library(Mocktail::WebViewLauncher ALIAS mocktail_webview_launcher)
target_include_directories(mocktail_webview_launcher PUBLIC include)
target_link_libraries(mocktail_webview_launcher PUBLIC CURL::libcurl)
mocktail_apply_compile_options(mocktail_webview_launcher)

add_library(mocktail_webview_helper_policy STATIC
  src/webview/webview_helper_policy.cc
)
add_library(Mocktail::WebViewHelperPolicy ALIAS mocktail_webview_helper_policy)
target_include_directories(mocktail_webview_helper_policy PUBLIC src
  PRIVATE include)
target_link_libraries(mocktail_webview_helper_policy PUBLIC
  PkgConfig::WEBKITGTK6
  nlohmann_json::nlohmann_json
)
mocktail_apply_compile_options(mocktail_webview_helper_policy)

add_executable(mocktail_webview_helper
  src/webview/mocktail_webview_helper.cc
)
target_link_libraries(mocktail_webview_helper PRIVATE
  Mocktail::WebViewLauncher
  Mocktail::WebViewHelperPolicy
  Mocktail::Runtime
  PkgConfig::GTK4
  PkgConfig::WEBKITGTK6
)
mocktail_apply_compile_options(mocktail_webview_helper)

add_library(mocktail_auth_runtime_composition STATIC
  src/runtime/auth_runtime_composition.cc
  src/runtime/webview_roblox_cookie.cc
)
add_library(Mocktail::AuthRuntimeComposition ALIAS
  mocktail_auth_runtime_composition)
target_include_directories(mocktail_auth_runtime_composition PUBLIC include)
target_link_libraries(mocktail_auth_runtime_composition PUBLIC
  mocktail_legacy_jnivm
  mocktail_runtime
  mocktail_services
)
mocktail_apply_compile_options(mocktail_auth_runtime_composition)

add_library(mocktail_linker STATIC
  src/linker/linker.cc
)
target_include_directories(mocktail_linker PUBLIC include)
target_link_libraries(mocktail_linker PUBLIC
  dl
  linker
  mocktail_compat
  mocktail_bionic_stdio_runtime
  mocktail_bionic_abi_exports
)
mocktail_apply_compile_options(mocktail_linker)
target_compile_definitions(mocktail_linker PUBLIC MOCKTAIL_USE_BIONIC_LINKER=1)
# The Bionic linker expects IPLT boundaries that host executables do not have.
target_link_options(mocktail_linker INTERFACE
  -Wl,--defsym=__rela_iplt_start=0
  -Wl,--defsym=__rela_iplt_end=0
)

add_library(libc_shim STATIC
  src/libc_shim/libc_shim.cc
)
target_include_directories(libc_shim PUBLIC include)
mocktail_apply_compile_options(libc_shim)
target_link_libraries(mocktail_linker PUBLIC libc_shim)

add_subdirectory(stubs)
foreach(stub_target IN ITEMS
    stub_sys_m stub_sys_z stub_sys_dl stub_sys_c
    stub_android stub_log stub_mediandk stub_openmax
    stub_egl stub_glesv2 stub_vulkan)
  mocktail_apply_compile_options(${stub_target})
endforeach()

add_library(mocktail_window STATIC
  src/window/guest_lua_app_surface_recovery.cc
  src/window/roblox_fullscreen_menu_request_gate.cc
  src/window/video_driver_policy.cc
  src/window/window.cc
  src/window/window_creation_policy.cc
  src/window/window_fullscreen_request_gate.cc
  src/window/window_game_surface_bridge.cc
  src/window/window_pointer_capture_owner.cc
  src/window/window_resize_readiness_gate.cc
  src/window/right_drag_motion_trace.cc
  src/window/window_state_store.cc
  src/window/window_surface_lifecycle.cc
  src/window/window_text_input_owner.cc
)
target_include_directories(mocktail_window PUBLIC src)
mocktail_apply_compile_options(mocktail_window)
target_link_libraries(mocktail_window PUBLIC
  Mocktail::PlatformSdl
  Mocktail::SdlVulkanWsi
  SDL3::SDL3
  ${CMAKE_DL_LIBS}
  PRIVATE Mocktail::Runtime Mocktail::GlesTextOverlay Mocktail::GraphicsFoundation
)

add_library(mocktail_roblox_output_device_runtime STATIC
  src/audio/roblox_output_device_bridge.cc
)
target_include_directories(mocktail_roblox_output_device_runtime PUBLIC include)
target_include_directories(mocktail_roblox_output_device_runtime PRIVATE src)
target_link_libraries(mocktail_roblox_output_device_runtime PUBLIC
  mocktail_compat
  Mocktail::AudioSdl
  PRIVATE mocktail_linker
)
mocktail_apply_compile_options(mocktail_roblox_output_device_runtime)

add_library(mocktail_roblox_fullscreen_runtime STATIC
  src/runtime/roblox_fullscreen_runtime_bridge.cc
)
target_include_directories(mocktail_roblox_fullscreen_runtime PUBLIC include)
target_include_directories(mocktail_roblox_fullscreen_runtime PRIVATE src)
target_link_libraries(mocktail_roblox_fullscreen_runtime PUBLIC
  mocktail_compat
  PRIVATE
    mocktail_linker
    mocktail_window
    stub_log
)
mocktail_apply_compile_options(mocktail_roblox_fullscreen_runtime)

include(${CMAKE_SOURCE_DIR}/cmake/MocktailInput.cmake)

add_library(mocktail_experience_runtime STATIC
  src/runtime/jnivm_platform_web_callbacks.cc
  src/runtime/roblox_experience_composition.cc
  src/runtime/roblox_fresh_game_launch_controller.cc
  src/runtime/roblox_lua_app_restart.cc
  src/runtime/roblox_platform_web_symbols.cc
)
add_library(Mocktail::ExperienceRuntime ALIAS mocktail_experience_runtime)
target_include_directories(mocktail_experience_runtime PUBLIC include)
target_include_directories(mocktail_experience_runtime PRIVATE src)
target_link_libraries(mocktail_experience_runtime PUBLIC
  Mocktail::Runtime
  Mocktail::WebViewLauncher
  PkgConfig::UTF8PROC
  PRIVATE
    Mocktail::AuthRuntimeComposition
    Mocktail::LegacyJni
    mocktail_linker
    mocktail_window
)
mocktail_apply_compile_options(mocktail_experience_runtime)

# Compatibility exports still used by the old startup path.
add_library(mocktail_bionic_abi_exports STATIC
  src/compat/bionic_abi_exports.cc
  src/compat/http_client_spin_guard.cc
)
target_include_directories(mocktail_bionic_abi_exports
  PUBLIC include
  PRIVATE src
)
mocktail_apply_compile_options(mocktail_bionic_abi_exports)
# These exported Bionic FORTIFY symbols intentionally overlap glibc's
# __*_chk entry points.  When the bridge is visible to whole-program LTO,
# GCC can fold a fortified host call back into its own compatibility wrapper
# and turn the resulting tail recursion into an infinite loop.  Keep this
# translation unit opaque to interprocedural optimization and make its calls
# to the host C library explicit external calls.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  set_property(SOURCE src/compat/bionic_abi_exports.cc APPEND PROPERTY
    COMPILE_OPTIONS
      -fno-lto
      -fno-builtin
  )
endif()
target_link_libraries(mocktail_bionic_abi_exports PRIVATE
  mocktail_bionic_stdio_runtime
  mocktail_window
  Threads::Threads
)

add_library(mocktail_jni_onload_watchdog STATIC
  src/legacy/jni_onload_watchdog.cc
)
target_include_directories(mocktail_jni_onload_watchdog PUBLIC include)
target_link_libraries(mocktail_jni_onload_watchdog PUBLIC
  mocktail_failure_dialog_runtime
  Threads::Threads
)
mocktail_apply_compile_options(mocktail_jni_onload_watchdog)

add_library(nightcap_media_watcher STATIC
  src/plugins/nightcap/media_watcher.cc
)
target_include_directories(nightcap_media_watcher PUBLIC src)
target_link_libraries(nightcap_media_watcher
  PUBLIC nlohmann_json::nlohmann_json Threads::Threads PRIVATE PkgConfig::GIO)
mocktail_apply_compile_options(nightcap_media_watcher)

add_library(nightcap_panel_renderer STATIC
  src/plugins/nightcap/panel_renderer.cc
)
target_include_directories(nightcap_panel_renderer PUBLIC src PRIVATE include)
target_link_libraries(nightcap_panel_renderer
  PUBLIC Nightcap::PluginHost Threads::Threads
  PRIVATE mocktail_input_runtime SDL3_ttf::SDL3_ttf PkgConfig::FONTCONFIG
    PkgConfig::LIBPNG)
mocktail_apply_compile_options(nightcap_panel_renderer)

add_library(mocktail_legacy_runtime STATIC
  src/legacy/legacy_runtime.cc
  src/plugins/nightcap/config_service.cc
  src/plugins/nightcap/game_phase_feed.cc
  src/plugins/nightcap/nightcap_plugins.cc
  src/runtime/roblox_text_input_jni_bridge.cc
)
set_property(SOURCE src/plugins/nightcap/nightcap_plugins.cc APPEND PROPERTY
  COMPILE_DEFINITIONS "MOCKTAIL_PROJECT_VERSION=\"${PROJECT_VERSION}\"")
target_include_directories(mocktail_legacy_runtime PRIVATE include src)
mocktail_apply_compile_options(mocktail_legacy_runtime)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # Diagnostics from signal handlers cannot handle a failed write.
  set_property(SOURCE src/legacy/legacy_runtime.cc APPEND PROPERTY
    COMPILE_OPTIONS -Wno-unused-result
  )
endif()
target_link_libraries(mocktail_legacy_runtime PRIVATE
  Nightcap::PluginHost
  nightcap_media_watcher
  nightcap_panel_renderer
  mocktail_jni_onload_watchdog
  mocktail_legacy_jnivm
  mocktail_compat
  mocktail_runtime
  mocktail_input_runtime
  mocktail_experience_runtime
  mocktail_services
  mocktail_linker
  mocktail_bionic_abi_exports
  libc_shim
  mocktail_window
  mocktail_graphics_foundation
  mocktail_audio_sdl
)
target_compile_definitions(mocktail_legacy_runtime PRIVATE
  "MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST=\"${MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST}\""
)

add_executable(mocktail src/main.cc)
target_include_directories(mocktail PRIVATE include src)
mocktail_apply_compile_options(mocktail)
target_compile_definitions(mocktail PRIVATE
  "MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST=\"${MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST}\""
)
option(NIGHTCAP_ALLOW_ATTACH
  "Leave the game open to debuggers, profilers, memory readers and LD_PRELOAD" OFF)
if(NIGHTCAP_ALLOW_ATTACH)
  target_compile_definitions(mocktail PRIVATE NIGHTCAP_ALLOW_ATTACH=1)
endif()
target_link_libraries(mocktail PRIVATE
  Mocktail::VR
  mocktail_legacy_runtime
  Mocktail::SettingsModel
  Nightcap::PluginCore
  mocktail_auth_runtime_composition
  mocktail_failure_dialog_runtime
  mocktail_fmod_jni_audio_bridge
  mocktail_roblox_output_device_runtime
  mocktail_roblox_fullscreen_runtime
  mocktail_window
  libc_shim
)

# Libraries loaded with dlopen() need the stub symbols.
target_link_options(mocktail PRIVATE
  -Wl,--export-dynamic
)

# Native FreeBSD helper for Linuxulator's unsupported DF socket option.
# The helper is x86-64 assembly; other host architectures have nothing to
# assemble.
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  set(MOCKTAIL_BUILD_FREEBSD_SOCKET_HELPER OFF)
endif()
option(MOCKTAIL_BUILD_FREEBSD_SOCKET_HELPER
  "Build the native FreeBSD Linuxulator socket helper" ON)
if(MOCKTAIL_BUILD_FREEBSD_SOCKET_HELPER)
find_program(MOCKTAIL_LLD_EXECUTABLE NAMES ld.lld REQUIRED)
find_program(MOCKTAIL_ELFEDIT_EXECUTABLE NAMES elfedit REQUIRED)
get_filename_component(MOCKTAIL_LLD_DIRECTORY
  "${MOCKTAIL_LLD_EXECUTABLE}" DIRECTORY)
set(MOCKTAIL_FREEBSD_SOCKET_HELPER
  "${CMAKE_BINARY_DIR}/mocktail_freebsd_socket_helper")
add_custom_command(
  OUTPUT "${MOCKTAIL_FREEBSD_SOCKET_HELPER}"
  COMMAND "${CMAKE_CXX_COMPILER}"
    -x assembler-with-cpp
    -nostdlib
    -static
    -no-pie
    "-B${MOCKTAIL_LLD_DIRECTORY}/"
    -fuse-ld=lld
    -Wl,-e,_start,--build-id=none,-z,noexecstack
    -o "${MOCKTAIL_FREEBSD_SOCKET_HELPER}"
    "${CMAKE_SOURCE_DIR}/src/compat/freebsd_socket_helper.S"
  COMMAND "${MOCKTAIL_ELFEDIT_EXECUTABLE}"
    --output-osabi FreeBSD "${MOCKTAIL_FREEBSD_SOCKET_HELPER}"
  DEPENDS "${CMAKE_SOURCE_DIR}/src/compat/freebsd_socket_helper.S"
  COMMENT "Building native FreeBSD Linuxulator socket helper"
  VERBATIM
)
add_custom_target(mocktail_freebsd_socket_helper_build ALL
  DEPENDS "${MOCKTAIL_FREEBSD_SOCKET_HELPER}"
)
add_dependencies(mocktail mocktail_freebsd_socket_helper_build)
endif()

# Update approvals are tied to the runtime's build ID. Some toolchains, such as
# nixpkgs', do not emit one by default.
target_link_options(mocktail PRIVATE "LINKER:--build-id=sha1")

set_target_properties(mocktail PROPERTIES
  BUILD_RPATH   "\$ORIGIN"
  INSTALL_RPATH "\$ORIGIN;\$ORIGIN/../${CMAKE_INSTALL_LIBDIR}/mocktail"
)

set(MOCKTAIL_INSTALL_RUNTIME_DIR "${CMAKE_INSTALL_LIBDIR}/mocktail")
set(MOCKTAIL_INSTALL_DATA_DIR "${CMAKE_INSTALL_DATADIR}/mocktail")

install(TARGETS mocktail
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(TARGETS
    mocktail
    mocktail_updater
    mocktail_failure_dialog
    mocktail_settings
    mocktail_webview_helper
    mocktail_cookie_helper
    nightcap_plugins
    mocktail_audio_sdl
    mocktail_opensles
    stub_sys_m
    stub_sys_z
    stub_sys_dl
    stub_sys_c
    stub_android
    stub_log
    stub_mediandk
    stub_openmax
    stub_egl
    stub_glesv2
    stub_vulkan
  RUNTIME DESTINATION "${MOCKTAIL_INSTALL_RUNTIME_DIR}"
  LIBRARY DESTINATION "${MOCKTAIL_INSTALL_RUNTIME_DIR}"
)
if(MOCKTAIL_BUILD_FREEBSD_SOCKET_HELPER)
install(PROGRAMS "${MOCKTAIL_FREEBSD_SOCKET_HELPER}"
  DESTINATION "${MOCKTAIL_INSTALL_RUNTIME_DIR}"
)
endif()
install(FILES
    config/roblox_compatibility.json
    config/roblox_signing_certificates.json
  DESTINATION "${MOCKTAIL_INSTALL_DATA_DIR}/metadata"
)
# MIT requires the notice to travel with nightcap_plugins.
install(FILES third_party/quickjs-ng/LICENSE
  DESTINATION "${MOCKTAIL_INSTALL_DATA_DIR}/licenses"
  RENAME quickjs-ng.txt
)
if(MOCKTAIL_ENABLE_VR)
  # The VR renderer embeds SMAA's MIT-licensed lookup textures.
  install(FILES third_party/smaa/LICENSE.txt
    DESTINATION "${MOCKTAIL_INSTALL_DATA_DIR}/licenses"
    RENAME smaa.txt
  )
  if(NOT MOCKTAIL_USE_SYSTEM_OPENXR)
    # The OpenXR loader and its bundled jsoncpp are linked statically.
    install(FILES third_party/OpenXR-SDK/LICENSE
      DESTINATION "${MOCKTAIL_INSTALL_DATA_DIR}/licenses"
      RENAME openxr-sdk.txt
    )
    install(FILES third_party/OpenXR-SDK/src/external/jsoncpp/LICENSE
      DESTINATION "${MOCKTAIL_INSTALL_DATA_DIR}/licenses"
      RENAME jsoncpp.txt
    )
  endif()
endif()
# The installed desktop entry names the binary by its install path, so it
# launches from sessions whose PATH lacks the install prefix. Uses the prefix
# given at install time, not the configure-time one.
install(CODE "
  set(MOCKTAIL_DESKTOP_BINDIR \"${CMAKE_INSTALL_BINDIR}\")
  if(NOT IS_ABSOLUTE \"\${MOCKTAIL_DESKTOP_BINDIR}\")
    set(MOCKTAIL_DESKTOP_BINDIR \"\${CMAKE_INSTALL_PREFIX}/\${MOCKTAIL_DESKTOP_BINDIR}\")
  endif()
  file(READ \"${CMAKE_SOURCE_DIR}/packaging/io.github.CoderDayton.nightcap.desktop\"
       MOCKTAIL_DESKTOP_ENTRY)
  string(REPLACE \"Exec=env SDL_VIDEODRIVER=wayland,x11 mocktail %u\"
         \"Exec=env SDL_VIDEODRIVER=wayland,x11 \${MOCKTAIL_DESKTOP_BINDIR}/mocktail %u\"
         MOCKTAIL_DESKTOP_ENTRY \"\${MOCKTAIL_DESKTOP_ENTRY}\")
  string(REPLACE \"Exec=mocktail --settings\"
         \"Exec=\${MOCKTAIL_DESKTOP_BINDIR}/mocktail --settings\"
         MOCKTAIL_DESKTOP_ENTRY \"\${MOCKTAIL_DESKTOP_ENTRY}\")
  file(WRITE \"${CMAKE_BINARY_DIR}/io.github.CoderDayton.nightcap.desktop\"
       \"\${MOCKTAIL_DESKTOP_ENTRY}\")
  file(INSTALL \"${CMAKE_BINARY_DIR}/io.github.CoderDayton.nightcap.desktop\"
       DESTINATION \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications\")
")
install(FILES packaging/io.github.CoderDayton.nightcap.metainfo.xml
  DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo"
)
install(FILES packaging/io.github.CoderDayton.nightcap.svg
  DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
)
set(MOCKTAIL_HICOLOR_ICON_SIZES
  16 22 24 32 36 48 64 72 96 128 192 256 512
)
# Generated icons are committed, so ImageMagick is not a build dependency.
foreach(icon_size IN LISTS MOCKTAIL_HICOLOR_ICON_SIZES)
  install(FILES
      "packaging/icons/hicolor/${icon_size}x${icon_size}/apps/io.github.CoderDayton.nightcap.png"
    DESTINATION
      "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${icon_size}x${icon_size}/apps"
  )
endforeach()
install(CODE "
  if(NOT DEFINED ENV{DESTDIR} OR \"\$ENV{DESTDIR}\" STREQUAL \"\")
    find_program(MOCKTAIL_GTK_UPDATE_ICON_CACHE gtk-update-icon-cache)
    if(MOCKTAIL_GTK_UPDATE_ICON_CACHE)
      execute_process(
        COMMAND \"\${MOCKTAIL_GTK_UPDATE_ICON_CACHE}\" --force
                --ignore-theme-index
                \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor\"
        RESULT_VARIABLE MOCKTAIL_ICON_CACHE_RESULT
      )
      if(NOT MOCKTAIL_ICON_CACHE_RESULT EQUAL 0)
        message(WARNING \"Failed to refresh the hicolor icon cache\")
      endif()
    endif()
    find_program(MOCKTAIL_UPDATE_DESKTOP_DATABASE update-desktop-database)
    if(MOCKTAIL_UPDATE_DESKTOP_DATABASE)
      execute_process(
        COMMAND \"\${MOCKTAIL_UPDATE_DESKTOP_DATABASE}\" -q
                \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications\"
        RESULT_VARIABLE MOCKTAIL_DESKTOP_DATABASE_RESULT
      )
      if(NOT MOCKTAIL_DESKTOP_DATABASE_RESULT EQUAL 0)
        message(WARNING \"Failed to refresh the desktop MIME cache\")
      endif()
    endif()
  endif()
")

set(MOCKTAIL_PACKAGE_NAMES mocktail mocktail-nightly nightcap nightcap-nightly)
set(MOCKTAIL_PACKAGE_NAME "mocktail" CACHE STRING
  "Native package name"
)
set(MOCKTAIL_PACKAGE_VERSION "${PROJECT_VERSION}" CACHE STRING
  "Native package version"
)
set(MOCKTAIL_PACKAGE_VERSION_SUFFIX "" CACHE STRING
  "Native package version suffix"
)
if(NOT MOCKTAIL_PACKAGE_NAME IN_LIST MOCKTAIL_PACKAGE_NAMES)
  string(JOIN ", " MOCKTAIL_PACKAGE_NAMES_TEXT ${MOCKTAIL_PACKAGE_NAMES})
  message(FATAL_ERROR
    "MOCKTAIL_PACKAGE_NAME must be one of ${MOCKTAIL_PACKAGE_NAMES_TEXT}")
endif()

set(CPACK_PACKAGE_NAME "${MOCKTAIL_PACKAGE_NAME}")
set(CPACK_PACKAGE_VERSION
  "${MOCKTAIL_PACKAGE_VERSION}${MOCKTAIL_PACKAGE_VERSION_SUFFIX}"
)
set(CPACK_PACKAGE_VENDOR "Nightcap")
set(CPACK_PACKAGE_CONTACT "vii <coderdayton14@gmail.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/CoderDayton/nightcap")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_DESCRIPTION
  "Runs the Android Roblox client on Linux."
)
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_STRIP_FILES TRUE)

set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "vii <coderdayton14@gmail.com>")
set(CPACK_DEBIAN_PACKAGE_SECTION "games")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)

set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_RELEASE_DIST ON)
set(CPACK_RPM_PACKAGE_LICENSE "Apache-2.0")
set(CPACK_RPM_PACKAGE_GROUP "Amusements/Games")
set(CPACK_RPM_PACKAGE_AUTOREQPROV ON)

# libmediandk opens libavcodec at runtime, which the automatic dependency
# scans cannot see. The major must match the headers it was built with.
if(MOCKTAIL_LIBAVCODEC_MAJOR)
  set(CPACK_DEBIAN_PACKAGE_DEPENDS "libavcodec${MOCKTAIL_LIBAVCODEC_MAJOR} | libavcodec-extra${MOCKTAIL_LIBAVCODEC_MAJOR}")
  set(CPACK_RPM_PACKAGE_REQUIRES "libavcodec.so.${MOCKTAIL_LIBAVCODEC_MAJOR}()(64bit)")
endif()

# Every variant installs the same /usr/bin/mocktail and /usr/share/mocktail,
# so only one of them can be present at a time.
set(MOCKTAIL_PACKAGE_SIBLINGS ${MOCKTAIL_PACKAGE_NAMES})
list(REMOVE_ITEM MOCKTAIL_PACKAGE_SIBLINGS "${MOCKTAIL_PACKAGE_NAME}")
string(JOIN ", " MOCKTAIL_PACKAGE_CONFLICTS ${MOCKTAIL_PACKAGE_SIBLINGS})
set(CPACK_DEBIAN_PACKAGE_CONFLICTS "${MOCKTAIL_PACKAGE_CONFLICTS}")
set(CPACK_DEBIAN_PACKAGE_REPLACES "${MOCKTAIL_PACKAGE_CONFLICTS}")
set(CPACK_RPM_PACKAGE_CONFLICTS "${MOCKTAIL_PACKAGE_CONFLICTS}")
include(CPack)

add_dependencies(mocktail all_stubs)
add_dependencies(mocktail mocktail_failure_dialog mocktail_settings)
add_dependencies(mocktail mocktail_webview_helper mocktail_cookie_helper
  nightcap_plugins)

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

# Manual benchmarks, built only on request (make bench, make bench-startup).
add_executable(jnivm_session_benchmark EXCLUDE_FROM_ALL
  tests/perf/jnivm_session_benchmark.cc)
target_link_libraries(jnivm_session_benchmark PRIVATE
  Mocktail::LegacyJni Threads::Threads)
enable_language(C)
add_library(mocktail_heap_counter MODULE EXCLUDE_FROM_ALL
  tests/perf/heap_counter.c)
