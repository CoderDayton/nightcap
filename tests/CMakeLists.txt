# Modified by vii from komaruworld/mocktail. See README "About this fork".
# Copyright 2026 Mocktail Project Authors
#
# Licensed under the Apache License, Version 2.0 (the "License")

find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Test-only implicit Vulkan layer that captures GPU-level native stereo
# evidence (eye render-pass counts and per-eye pixel readback).
# Never linked into production code.
add_library(mocktail_vr_evidence_layer MODULE vr/vr_evidence_layer.cc)
target_link_libraries(mocktail_vr_evidence_layer PRIVATE Vulkan::Headers
  ${CMAKE_DL_LIBS})
mocktail_apply_compile_options(mocktail_vr_evidence_layer)
set_target_properties(mocktail_vr_evidence_layer PROPERTIES
  PREFIX "lib" OUTPUT_NAME "mocktail_vr_evidence_layer")
file(GENERATE
  OUTPUT "${CMAKE_BINARY_DIR}/tests/vr/VkLayer_mocktail_vr_evidence.json"
  CONTENT [=[{
  "file_format_version": "1.2.0",
  "layer": {
    "name": "VK_LAYER_MOCKTAIL_vr_evidence",
    "type": "GLOBAL",
    "library_path": "$<TARGET_FILE:mocktail_vr_evidence_layer>",
    "api_version": "1.3.280",
    "implementation_version": "1",
    "description": "Mocktail VR native stereo evidence capture (test-only)",
    "disable_environment": {"MOCKTAIL_VR_EVIDENCE_LAYER_DISABLE": "1"}
  }
}
]=])

add_executable(vr_mirror_test vr/vr_mirror_test.cc vr/runtime_detection_test.cc)
target_link_libraries(vr_mirror_test PRIVATE Mocktail::VR GTest::gtest_main)
mocktail_apply_compile_options(vr_mirror_test)
add_executable(vr_pose_math_test vr/vr_pose_math_test.cc)
target_include_directories(vr_pose_math_test PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(vr_pose_math_test PRIVATE GTest::gtest_main)
mocktail_apply_compile_options(vr_pose_math_test)
add_executable(xr_controller_test vr/xr_controller_test.cc)
target_link_libraries(xr_controller_test PRIVATE Mocktail::VR GTest::gtest_main)
mocktail_apply_compile_options(xr_controller_test)
add_executable(virtual_keyboard_test vr/virtual_keyboard_test.cc)
target_link_libraries(virtual_keyboard_test PRIVATE Mocktail::VR GTest::gtest_main)
mocktail_apply_compile_options(virtual_keyboard_test)
add_executable(emoji_catalog_test vr/emoji_catalog_test.cc)
target_link_libraries(emoji_catalog_test PRIVATE Mocktail::VR GTest::gtest_main)
mocktail_apply_compile_options(emoji_catalog_test)
gtest_discover_tests(emoji_catalog_test)
add_executable(vr_evidence_layer_test vr/vr_evidence_layer_test.cc)
target_link_libraries(vr_evidence_layer_test PRIVATE Vulkan::Headers
  ${CMAKE_DL_LIBS} GTest::gtest_main)
mocktail_apply_compile_options(vr_evidence_layer_test)

add_executable(roblox_vr_device_bridge_test vr/roblox_vr_device_bridge_test.cc)
target_include_directories(roblox_vr_device_bridge_test PRIVATE
  "${PROJECT_SOURCE_DIR}/src")
target_compile_definitions(roblox_vr_device_bridge_test PRIVATE
  "MOCKTAIL_TEST_BINARY_DIRECTORY=\"${CMAKE_CURRENT_BINARY_DIR}\"")
target_link_libraries(roblox_vr_device_bridge_test PRIVATE
  Mocktail::VR
  Mocktail::Compat
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_vr_device_bridge_test)

add_executable(roblox_vr_address_resolver_test
  vr/roblox_vr_address_resolver_test.cc)
target_include_directories(roblox_vr_address_resolver_test PRIVATE
  "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(roblox_vr_address_resolver_test PRIVATE
  Mocktail::VR
  Mocktail::Compat
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_vr_address_resolver_test)
if(MOCKTAIL_ENABLE_VR)
  add_executable(openxr_backend_test vr/openxr_backend_test.cc)
  target_include_directories(openxr_backend_test PRIVATE "${PROJECT_SOURCE_DIR}/third_party/OpenXR-SDK/include")
  target_link_libraries(openxr_backend_test PRIVATE Mocktail::VR GTest::gtest_main)
  gtest_discover_tests(openxr_backend_test)
  add_executable(virtual_keyboard_raster_test
    vr/virtual_keyboard_raster_test.cc)
  target_link_libraries(virtual_keyboard_raster_test PRIVATE
    Mocktail::VR GTest::gtest_main)
  mocktail_apply_compile_options(virtual_keyboard_raster_test)
  gtest_discover_tests(virtual_keyboard_raster_test)
  add_executable(vr_queue_submission_test vr/queue_submission_test.cc)
  target_link_libraries(vr_queue_submission_test PRIVATE
    Mocktail::VR stub_vulkan GTest::gtest_main)
  # The adapter looks up the backend's exported symbols at run time.
  set_target_properties(vr_queue_submission_test PROPERTIES ENABLE_EXPORTS ON)
  gtest_discover_tests(vr_queue_submission_test)
  # Loads the adapter with dlopen() like the runtime does, so it must not
  # link it; the adapter finds the backend through the exported symbols.
  add_executable(vr_queue_sharing_load_test vr/queue_sharing_load_test.cc)
  target_link_libraries(vr_queue_sharing_load_test PRIVATE
    Mocktail::VR ${CMAKE_DL_LIBS} GTest::gtest_main)
  target_compile_definitions(vr_queue_sharing_load_test PRIVATE
    "MOCKTAIL_TEST_VULKAN_ADAPTER=\"$<TARGET_FILE:stub_vulkan>\"")
  set_target_properties(vr_queue_sharing_load_test PROPERTIES
    ENABLE_EXPORTS ON)
  add_dependencies(vr_queue_sharing_load_test stub_vulkan)
  gtest_discover_tests(vr_queue_sharing_load_test)
  add_executable(gles_vr_transport_test vr/gles_transport_test.cc)
  target_include_directories(gles_vr_transport_test PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/third_party/OpenXR-SDK/include" ${MOCKTAIL_GLES3_INCLUDE_DIR})
  target_link_libraries(gles_vr_transport_test PRIVATE Mocktail::VR SDL3::SDL3 GTest::gtest_main)
  gtest_discover_tests(gles_vr_transport_test PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen")

  add_library(mocktail_test_openxr_runtime MODULE
    vr/fake_openxr_runtime.cc vr/fake_openxr_preview.cc)
  target_link_libraries(mocktail_test_openxr_runtime PRIVATE
    OpenXR::headers Vulkan::Headers)
  target_compile_definitions(mocktail_test_openxr_runtime PRIVATE
    XR_USE_GRAPHICS_API_VULKAN)
  set_target_properties(mocktail_test_openxr_runtime PROPERTIES
    CXX_VISIBILITY_PRESET hidden)
  mocktail_apply_compile_options(mocktail_test_openxr_runtime)
  add_test(NAME OpenXrProbeContract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/vr/probe_contract_test.py"
      "$<TARGET_FILE:mocktail_vr_probe>" "$<TARGET_FILE:mocktail_test_openxr_runtime>")
  add_test(NAME OpenXrPreviewContract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/vr/preview_contract_test.py"
      "$<TARGET_FILE:mocktail_vr_probe>" "$<TARGET_FILE:mocktail_test_openxr_runtime>"
      "$<TARGET_FILE:mocktail>")
  set_tests_properties(OpenXrPreviewContract PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
  # The checked-in SPIR-V must come from the current shaders/vr.
  add_test(NAME VrShaders.SpirvMatchesSources
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/scripts/generate_vr_shaders.py" --check)
  target_compile_definitions(openxr_backend_test PRIVATE
    "MOCKTAIL_TEST_OPENXR_RUNTIME=\"$<TARGET_FILE:mocktail_test_openxr_runtime>\"")
  add_dependencies(openxr_backend_test mocktail_test_openxr_runtime)
else()
  add_test(NAME OpenXrProbeDisabled
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/vr/probe_contract_test.py"
      --disabled "$<TARGET_FILE:mocktail>")
endif()

add_executable(jnivm_test
  jnivm_test.cc
)
target_link_libraries(jnivm_test PRIVATE
  Mocktail::Compat
  Mocktail::LegacyJni
  GTest::gtest_main
)

add_executable(jnivm_fmod_write_allocation_test
  jnivm_fmod_write_allocation_test.cc
)
target_link_libraries(jnivm_fmod_write_allocation_test PRIVATE
  Mocktail::LegacyJni
  GTest::gtest_main
)

add_executable(jnivm_fields_test jnivm_fields_test.cc)
target_link_libraries(jnivm_fields_test PRIVATE
  Mocktail::LegacyJni
  GTest::gtest_main
  Threads::Threads
)

add_executable(runtime_config_test runtime_config_test.cc)
target_link_libraries(runtime_config_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

find_program(MOCKTAIL_TEST_PYTHON python3)
find_program(MOCKTAIL_TEST_OPENSSL openssl)
if(MOCKTAIL_TEST_PYTHON)
  add_test(NAME PayloadImportRollbackTest.PreservesPreviousInstallation
    COMMAND ${MOCKTAIL_TEST_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/payload_import_rollback_test.py)
  set_tests_properties(PayloadImportRollbackTest.PreservesPreviousInstallation
    PROPERTIES TIMEOUT 180)
endif()

add_executable(settings_model_test settings_model_test.cc)
target_link_libraries(settings_model_test PRIVATE
  Mocktail::SettingsModel
  Mocktail::Update
  GTest::gtest_main
)

add_executable(fflag_presets_test fflag_presets_test.cc)
target_link_libraries(fflag_presets_test PRIVATE
  Mocktail::SettingsModel
  GTest::gtest_main
)

add_executable(cursor_slots_test cursor_slots_test.cc)
target_link_libraries(cursor_slots_test PRIVATE
  Mocktail::SettingsModel
  GTest::gtest_main
)

add_executable(sound_slots_test sound_slots_test.cc)
target_link_libraries(sound_slots_test PRIVATE
  Mocktail::SettingsModel
  GTest::gtest_main
)

add_executable(launcher_model_test launcher_model_test.cc)
target_link_libraries(launcher_model_test PRIVATE
  Mocktail::SettingsModel
  GTest::gtest_main
)
gtest_discover_tests(launcher_model_test)

add_executable(game_shortcut_test game_shortcut_test.cc)
target_link_libraries(game_shortcut_test PRIVATE
  Mocktail::SettingsModel
  GTest::gtest_main
)
gtest_discover_tests(game_shortcut_test)

add_executable(link_handler_test link_handler_test.cc)
target_link_libraries(link_handler_test PRIVATE
  Mocktail::SettingsModel
  PkgConfig::GIO
  GTest::gtest
)
gtest_discover_tests(link_handler_test)

add_executable(plugins_page_model_test plugins_page_model_test.cc)
target_link_libraries(plugins_page_model_test PRIVATE
  Mocktail::SettingsModel
  GTest::gtest_main
)
target_compile_definitions(plugins_page_model_test PRIVATE
  NIGHTCAP_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/docs/plugins/examples")
gtest_discover_tests(plugins_page_model_test)

add_executable(runtime_config_store_test runtime_config_store_test.cc)
target_link_libraries(runtime_config_store_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(runtime_config_editor_test runtime_config_editor_test.cc)
target_link_libraries(runtime_config_editor_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(runtime_config_file_test runtime_config_file_test.cc)
target_link_libraries(runtime_config_file_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
target_compile_definitions(runtime_config_file_test PRIVATE
  MOCKTAIL_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)

add_executable(discord_rpc_test discord_rpc_test.cc)
target_link_libraries(discord_rpc_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(live_config_test live_config_test.cc)
target_link_libraries(live_config_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(live_config_test)
gtest_discover_tests(live_config_test)

add_executable(nightcap_overlay_test
  overlay/border_test.cc
  overlay/editor_test.cc
  overlay/grid_test.cc
  overlay/saved_test.cc
  overlay/snap_test.cc
  overlay/spot_test.cc
  overlay/stack_test.cc
  overlay/input/feed_test.cc
  overlay/input/keys_overlay_test.cc
  overlay/input/pad_test.cc
)
target_link_libraries(nightcap_overlay_test PRIVATE
  Nightcap::Overlay
  GTest::gtest_main
)
# The tests use designated initializers.
set_target_properties(nightcap_overlay_test PROPERTIES CXX_STANDARD 20)
mocktail_apply_compile_options(nightcap_overlay_test)
gtest_discover_tests(nightcap_overlay_test)

add_executable(server_info_test server_info_test.cc)
target_link_libraries(server_info_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(server_info_test)

add_executable(server_info_overlay_test server_info_overlay_test.cc)
target_link_libraries(server_info_overlay_test PRIVATE
  Mocktail::InputRuntime
  GTest::gtest_main
)
mocktail_apply_compile_options(server_info_overlay_test)
gtest_discover_tests(server_info_overlay_test)

add_executable(server_monitor_test server_monitor_test.cc)
target_link_libraries(server_monitor_test PRIVATE
  Mocktail::InputRuntime
  GTest::gtest_main
)
mocktail_apply_compile_options(server_monitor_test)
gtest_discover_tests(server_monitor_test)

add_executable(stun_ping_test stun_ping_test.cc)
target_link_libraries(stun_ping_test PRIVATE
  Mocktail::InputRuntime
  GTest::gtest_main
)
mocktail_apply_compile_options(stun_ping_test)
gtest_discover_tests(stun_ping_test)

add_executable(server_history_test server_history_test.cc)
target_link_libraries(server_history_test PRIVATE
  Mocktail::InputRuntime
  GTest::gtest_main
)
mocktail_apply_compile_options(server_history_test)
gtest_discover_tests(server_history_test)

add_executable(place_cache_test place_cache_test.cc)
target_link_libraries(place_cache_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(place_cache_test)
gtest_discover_tests(place_cache_test)

add_executable(https_json_test https_json_test.cc)
target_link_libraries(https_json_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(https_json_test)

add_executable(server_status_test server_status_test.cc)
target_link_libraries(server_status_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(server_status_test)

add_executable(roblox_share_link_test roblox_share_link_test.cc)
target_link_libraries(roblox_share_link_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_share_link_test)

add_executable(bionic_datagram_observer_test bionic_datagram_observer_test.cc)
target_link_libraries(bionic_datagram_observer_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
mocktail_apply_compile_options(bionic_datagram_observer_test)

add_executable(bionic_local_proxy_test bionic_local_proxy_test.cc)
target_link_libraries(bionic_local_proxy_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
mocktail_apply_compile_options(bionic_local_proxy_test)

add_executable(android_log_observer_test android_log_observer_test.cc)
target_link_libraries(android_log_observer_test PRIVATE
  stub_log
  GTest::gtest_main
)
target_include_directories(android_log_observer_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
mocktail_apply_compile_options(android_log_observer_test)

foreach(nightcap_test
    nightcap_release_test
    nightcap_install_method_test
    nightcap_self_update_test)
  add_executable(${nightcap_test} ${nightcap_test}.cc)
  target_link_libraries(${nightcap_test} PRIVATE
    Mocktail::Update
    GTest::gtest_main
  )
  mocktail_apply_compile_options(${nightcap_test})
  gtest_discover_tests(${nightcap_test})
endforeach()

foreach(plugin_test
    plugin_capability_test
    plugin_launch_layers_test
    plugin_manifest_test
    plugin_panel_test
    plugin_prefs_test
    plugin_state_store_test
    plugin_wire_test)
  add_executable(${plugin_test} ${plugin_test}.cc)
  target_link_libraries(${plugin_test} PRIVATE
    Nightcap::PluginCore
    GTest::gtest_main
    Threads::Threads
  )
  mocktail_apply_compile_options(${plugin_test})
  gtest_discover_tests(${plugin_test})
endforeach()

foreach(plugin_test plugin_fetch_test plugin_files_test)
  add_executable(${plugin_test} ${plugin_test}.cc)
  target_include_directories(${plugin_test} PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(${plugin_test} PRIVATE
    Nightcap::PluginHost
    GTest::gtest_main
  )
  mocktail_apply_compile_options(${plugin_test})
  gtest_discover_tests(${plugin_test})
endforeach()

add_executable(plugin_config_test plugin_config_test.cc
  ${PROJECT_SOURCE_DIR}/src/plugins/nightcap/config_service.cc)
target_include_directories(plugin_config_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(plugin_config_test PRIVATE
  Mocktail::SettingsModel
  Nightcap::PluginHost
  GTest::gtest_main
)
mocktail_apply_compile_options(plugin_config_test)
gtest_discover_tests(plugin_config_test)

add_executable(plugin_quickjs_test plugin_quickjs_test.cc)
target_link_libraries(plugin_quickjs_test PRIVATE qjs GTest::gtest_main)
mocktail_apply_compile_options(plugin_quickjs_test)
gtest_discover_tests(plugin_quickjs_test)
add_executable(plugin_helper_test plugin_helper_test.cc)
target_link_libraries(plugin_helper_test PRIVATE
  Nightcap::PluginCore
  GTest::gtest_main
)
target_compile_definitions(plugin_helper_test PRIVATE
  NIGHTCAP_PLUGINS_HELPER="$<TARGET_FILE:nightcap_plugins>")
add_dependencies(plugin_helper_test nightcap_plugins)
mocktail_apply_compile_options(plugin_helper_test)
gtest_discover_tests(plugin_helper_test)
add_executable(game_phase_feed_test game_phase_feed_test.cc
  ${PROJECT_SOURCE_DIR}/src/plugins/nightcap/game_phase_feed.cc)
target_include_directories(game_phase_feed_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(game_phase_feed_test PRIVATE
  nlohmann_json::nlohmann_json
  Threads::Threads
  GTest::gtest_main
)
mocktail_apply_compile_options(game_phase_feed_test)
gtest_discover_tests(game_phase_feed_test)
add_executable(plugin_lockdown_probe plugin_lockdown_probe.cc
  ${PROJECT_SOURCE_DIR}/src/plugins/helper/lockdown.cc)
target_include_directories(plugin_lockdown_probe PRIVATE
  ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(plugin_lockdown_probe PRIVATE Threads::Threads)
mocktail_apply_compile_options(plugin_lockdown_probe)
add_test(NAME PluginLockdownTest
  COMMAND plugin_lockdown_probe ${PROJECT_SOURCE_DIR}/CMakeLists.txt)
add_executable(plugin_host_test plugin_host_test.cc)
target_include_directories(plugin_host_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(plugin_host_test PRIVATE
  Nightcap::PluginHost
  GTest::gtest_main
)
target_compile_definitions(plugin_host_test PRIVATE
  NIGHTCAP_PLUGINS_HELPER="$<TARGET_FILE:nightcap_plugins>"
  NIGHTCAP_LOCKDOWN_PROBE="$<TARGET_FILE:plugin_lockdown_probe>"
  NIGHTCAP_SECRET_FILE="${PROJECT_SOURCE_DIR}/CMakeLists.txt")
add_dependencies(plugin_host_test nightcap_plugins plugin_lockdown_probe)
mocktail_apply_compile_options(plugin_host_test)
gtest_discover_tests(plugin_host_test)
add_executable(media_watcher_test media_watcher_test.cc)
target_link_libraries(media_watcher_test PRIVATE
  nightcap_media_watcher
  PkgConfig::GIO
  GTest::gtest_main
)
mocktail_apply_compile_options(media_watcher_test)
gtest_discover_tests(media_watcher_test)

add_executable(panel_renderer_test panel_renderer_test.cc)
target_link_libraries(panel_renderer_test PRIVATE
  nightcap_panel_renderer
  mocktail_input_runtime
  PkgConfig::LIBPNG
  GTest::gtest_main
)
mocktail_apply_compile_options(panel_renderer_test)
gtest_discover_tests(panel_renderer_test)

add_executable(plugin_capabilities_test plugin_capabilities_test.cc)
target_include_directories(plugin_capabilities_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(plugin_capabilities_test PRIVATE
  Nightcap::PluginHost
  GTest::gtest_main
)
target_compile_definitions(plugin_capabilities_test PRIVATE
  NIGHTCAP_PLUGINS_HELPER="$<TARGET_FILE:nightcap_plugins>"
  NIGHTCAP_ROBLOX_SERVER="${CMAKE_CURRENT_SOURCE_DIR}/plugin_roblox_server.py"
  NIGHTCAP_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/docs/plugins/examples")
add_dependencies(plugin_capabilities_test nightcap_plugins)
mocktail_apply_compile_options(plugin_capabilities_test)
gtest_discover_tests(plugin_capabilities_test)
add_test(NAME PluginEngineImportsTest
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/plugin_engine_imports_test.sh
          ${CMAKE_NM} $<TARGET_FILE:qjs>)

add_executable(native_update_helper_fixture native_update_helper_fixture.cc)
add_executable(native_progress_helper_fixture native_progress_helper_fixture.cc)
mocktail_apply_compile_options(native_update_helper_fixture)
mocktail_apply_compile_options(native_progress_helper_fixture)

add_executable(payload_update_preflight_test payload_update_preflight_test.cc)
target_link_libraries(payload_update_preflight_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
target_compile_definitions(payload_update_preflight_test PRIVATE
  "MOCKTAIL_TEST_UPDATE_HELPER=\"$<TARGET_FILE:native_update_helper_fixture>\""
  "MOCKTAIL_TEST_PROGRESS_HELPER=\"$<TARGET_FILE:native_progress_helper_fixture>\""
)
add_dependencies(payload_update_preflight_test
  native_update_helper_fixture
  native_progress_helper_fixture
)
if(MOCKTAIL_TEST_PYTHON)
  add_test(NAME UpdateLaunchEnvironmentTest.ConfiguredBackend
    COMMAND ${MOCKTAIL_TEST_PYTHON}
      ${CMAKE_CURRENT_SOURCE_DIR}/updater_launch_environment_test.py
      $<TARGET_FILE:mocktail> $<TARGET_FILE:native_update_helper_fixture>)
  set_tests_properties(UpdateLaunchEnvironmentTest.ConfiguredBackend PROPERTIES TIMEOUT 60)
endif()

add_executable(native_update_test native_update_test.cc)
target_link_libraries(native_update_test PRIVATE
  Mocktail::Update
  GTest::gtest_main
)
target_compile_definitions(native_update_test PRIVATE
  MOCKTAIL_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)

add_executable(roblox_update_offer_test roblox_update_offer_test.cc)
target_link_libraries(roblox_update_offer_test PRIVATE
  Mocktail::Update
  GTest::gtest_main
)

add_executable(http_download_fixture http_download_fixture.cc)
target_link_libraries(http_download_fixture PRIVATE Mocktail::Update)
mocktail_apply_compile_options(http_download_fixture)
if(MOCKTAIL_TEST_PYTHON AND MOCKTAIL_TEST_OPENSSL)
  add_test(NAME HttpDownloadIntegrationTest.Resume
    COMMAND ${MOCKTAIL_TEST_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/http_download_integration_test.py
            $<TARGET_FILE:http_download_fixture> ${MOCKTAIL_TEST_OPENSSL})
  set_tests_properties(HttpDownloadIntegrationTest.Resume PROPERTIES TIMEOUT 60)
endif()

add_executable(compatibility_catalog_test compatibility_catalog_test.cc)
target_link_libraries(compatibility_catalog_test PRIVATE
  Mocktail::Update
  GTest::gtest_main
)

add_executable(apk_provider_test apk_provider_test.cc)
target_link_libraries(apk_provider_test PRIVATE
  Mocktail::Update
  GTest::gtest_main
)

add_executable(pinned_apk_provider_test pinned_apk_provider_test.cc)
target_link_libraries(pinned_apk_provider_test PRIVATE Mocktail::Update GTest::gtest_main)

add_executable(support_bundle_runtime_test support_bundle_runtime_test.cc)
target_link_libraries(support_bundle_runtime_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(vulkan_icd_selection_test vulkan_icd_selection_test.cc)
target_link_libraries(vulkan_icd_selection_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(session_log_test session_log_test.cc)
target_link_libraries(session_log_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(failure_dialog_test failure_dialog_test.cc)
target_link_libraries(failure_dialog_test PRIVATE
  Mocktail::FailureDialog
  GTest::gtest_main
)

add_executable(jni_onload_watchdog_test jni_onload_watchdog_test.cc)
target_link_libraries(jni_onload_watchdog_test PRIVATE
  mocktail_jni_onload_watchdog
  GTest::gtest_main
)
mocktail_apply_compile_options(jni_onload_watchdog_test)

add_executable(settings_launcher_test settings_launcher_test.cc)
target_link_libraries(settings_launcher_test PRIVATE
  Mocktail::FailureDialog
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(frame_rate_policy_test frame_rate_policy_test.cc)
target_link_libraries(frame_rate_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(performance_policy_test performance_policy_test.cc)
target_link_libraries(performance_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(texture_memory_policy_test texture_memory_policy_test.cc)
target_link_libraries(texture_memory_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(device_memory_profile_test device_memory_profile_test.cc)
target_link_libraries(device_memory_profile_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(display_size_test display_size_test.cc)
target_link_libraries(display_size_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_library(vulkan_host_fixture SHARED fixtures/vulkan_host_fixture.cc)
target_link_libraries(vulkan_host_fixture PRIVATE Vulkan::Headers)
mocktail_apply_compile_options(vulkan_host_fixture)

add_executable(vulkan_loader_adapter_test vulkan_loader_adapter_test.cc)
target_link_libraries(vulkan_loader_adapter_test PRIVATE
  Vulkan::Headers SDL3::SDL3 GTest::gtest_main ${CMAKE_DL_LIBS}
)
target_compile_definitions(vulkan_loader_adapter_test PRIVATE
  MOCKTAIL_VULKAN_HOST_FIXTURE="$<TARGET_FILE:vulkan_host_fixture>"
  MOCKTAIL_VULKAN_ADAPTER="$<TARGET_FILE:stub_vulkan>"
)
add_dependencies(vulkan_loader_adapter_test stub_vulkan vulkan_host_fixture)
# The adapter finds the test's window through symbols the executable exports.
set_target_properties(vulkan_loader_adapter_test PROPERTIES ENABLE_EXPORTS ON)
mocktail_apply_compile_options(vulkan_loader_adapter_test)

add_executable(http_client_policy_test http_client_policy_test.cc)
target_link_libraries(http_client_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(http_client_spin_guard_test http_client_spin_guard_test.cc)
target_link_libraries(http_client_spin_guard_test PRIVATE
  mocktail_bionic_abi_exports
  GTest::gtest_main
)

add_executable(crash_report_policy_test crash_report_policy_test.cc)
target_link_libraries(crash_report_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(game_mode_test game_mode_test.cc)
target_link_libraries(game_mode_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_library(game_mode_namespace_fixture SHARED
  game_mode_namespace_fixture.cc
)
set_target_properties(game_mode_namespace_fixture PROPERTIES
  OUTPUT_NAME gamemode
  VERSION 0.0.0
  SOVERSION 0
  LIBRARY_OUTPUT_DIRECTORY
    "${CMAKE_CURRENT_BINARY_DIR}/game_mode_namespace_fixture"
)
target_link_libraries(game_mode_namespace_fixture PRIVATE ${CMAKE_DL_LIBS})

add_executable(game_mode_link_namespace_test
  game_mode_link_namespace_test.cc
)
target_link_libraries(game_mode_link_namespace_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
target_link_options(game_mode_link_namespace_test PRIVATE
  -Wl,--export-dynamic
)
add_dependencies(game_mode_link_namespace_test game_mode_namespace_fixture)

add_executable(memory_limit_test memory_limit_test.cc)
target_link_libraries(memory_limit_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(memory_limit_test)

add_executable(runtime_paths_test runtime_paths_test.cc)
target_link_libraries(runtime_paths_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(custom_font_test custom_font_test.cc)
target_link_libraries(custom_font_test PRIVATE
  Mocktail::Runtime
  nlohmann_json::nlohmann_json
  GTest::gtest_main
)

add_executable(asset_overlay_names_test asset_overlay_names_test.cc)
target_link_libraries(asset_overlay_names_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(cursor_picture_source_test cursor_picture_source_test.cc)
target_link_libraries(cursor_picture_source_test PRIVATE
  Mocktail::Services
  GTest::gtest_main
)

add_executable(roblox_mouse_behavior_query_test
  roblox_mouse_behavior_query_test.cc)
target_link_libraries(roblox_mouse_behavior_query_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(roblox_cursor_hook_test roblox_cursor_hook_test.cc)
target_link_libraries(roblox_cursor_hook_test PRIVATE
  Mocktail::Runtime
  PkgConfig::LIBPNG
  GTest::gtest_main
)

add_executable(roblox_small_texture_hook_test
  roblox_small_texture_hook_test.cc)
target_link_libraries(roblox_small_texture_hook_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(roblox_http_failure_body_hook_test
  roblox_http_failure_body_hook_test.cc)
target_link_libraries(roblox_http_failure_body_hook_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(running_instance_test running_instance_test.cc)
target_link_libraries(running_instance_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(launcher_test launcher_test.cc)
target_link_libraries(launcher_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(launcher_test)
gtest_discover_tests(launcher_test)

add_executable(launch_options_test launch_options_test.cc)
target_link_libraries(launch_options_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(launch_options_test)
gtest_discover_tests(launch_options_test)

add_executable(roblox_cache_test roblox_cache_test.cc)
target_link_libraries(roblox_cache_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(ca_bundle_client_settings_test ca_bundle_client_settings_test.cc)
target_link_libraries(ca_bundle_client_settings_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(android_device_id_test android_device_id_test.cc)
target_link_libraries(android_device_id_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(appimage_menu_entry_test appimage_menu_entry_test.cc)
target_link_libraries(appimage_menu_entry_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(launch_program_test launch_program_test.cc)
target_link_libraries(launch_program_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(single_instance_lock_test single_instance_lock_test.cc)
target_link_libraries(single_instance_lock_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(external_launch_broker_test external_launch_broker_test.cc)
target_link_libraries(external_launch_broker_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(external_launch_broker_test)

add_executable(engine_pump_rest_test engine_pump_rest_test.cc)
target_link_libraries(engine_pump_rest_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(engine_pump_rest_test)

add_executable(supported_launch_policy_test supported_launch_policy_test.cc)
target_link_libraries(supported_launch_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
# A driver whose dependency sits outside every linker search path, like a
# host libvulkan_radeon.so needing Gentoo's /usr/lib/llvm/<N>/lib64 under
# the AppImage's bundled linker.
add_library(host_icd_dep_fixture SHARED host_icd_dep_fixture.cc)
set_target_properties(host_icd_dep_fixture PROPERTIES
  OUTPUT_NAME nightcap_host_icd_dep
  SOVERSION 1
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/host_icd_fixture/deps
)
add_library(host_icd_fixture SHARED host_icd_fixture.cc)
target_link_libraries(host_icd_fixture PRIVATE host_icd_dep_fixture)
set_target_properties(host_icd_fixture PROPERTIES
  SKIP_BUILD_RPATH ON
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/host_icd_fixture/icd
)
target_compile_definitions(supported_launch_policy_test PRIVATE
  "NIGHTCAP_TEST_HOST_ICD=\"$<TARGET_FILE:host_icd_fixture>\""
  "NIGHTCAP_TEST_HOST_ICD_DEP_DIR=\"$<TARGET_FILE_DIR:host_icd_dep_fixture>\""
)
add_dependencies(supported_launch_policy_test host_icd_fixture)

add_executable(process_launch_policy_test process_launch_policy_test.cc)
target_link_libraries(process_launch_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(process_launch_policy_test)

add_executable(platform_cache_migration_test
  platform_cache_migration_test.cc
)
target_link_libraries(platform_cache_migration_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(roblox_desktop_app_policy_test
  roblox_desktop_app_policy_test.cc
)
target_link_libraries(roblox_desktop_app_policy_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_desktop_app_policy_test)

add_executable(browser_tracker_service_test browser_tracker_service_test.cc)
target_link_libraries(browser_tracker_service_test PRIVATE
  Mocktail::Services
  GTest::gtest_main
)
mocktail_apply_compile_options(browser_tracker_service_test)

add_executable(command_line_test command_line_test.cc)
target_link_libraries(command_line_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(command_line_test)

add_executable(roblox_launch_uri_test roblox_launch_uri_test.cc)
target_link_libraries(roblox_launch_uri_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_launch_uri_test)

add_executable(webview_helper_launcher_test webview_helper_launcher_test.cc)
target_link_libraries(webview_helper_launcher_test PRIVATE
  Mocktail::WebViewLauncher
  GTest::gtest_main
)
mocktail_apply_compile_options(webview_helper_launcher_test)

add_executable(webview_helper_policy_test webview_helper_policy_test.cc)
target_link_libraries(webview_helper_policy_test PRIVATE
  Mocktail::WebViewHelperPolicy
  GTest::gtest_main
)
mocktail_apply_compile_options(webview_helper_policy_test)

add_executable(webview_roblox_cookie_test webview_roblox_cookie_test.cc)
target_link_libraries(webview_roblox_cookie_test PRIVATE
  Mocktail::AuthRuntimeComposition
  GTest::gtest_main
)
mocktail_apply_compile_options(webview_roblox_cookie_test)

add_executable(game_session_coordinator_test
  game_session_coordinator_test.cc
)
target_link_libraries(game_session_coordinator_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(game_session_coordinator_test)

add_executable(owned_pthread_test owned_pthread_test.cc)
target_link_libraries(owned_pthread_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(owned_pthread_test)

add_executable(roblox_capability_resolver_test
  roblox_capability_resolver_test.cc
)
target_link_libraries(roblox_capability_resolver_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(roblox_app_lifecycle_test
  roblox_app_lifecycle_test.cc
)
target_link_libraries(roblox_app_lifecycle_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
)

add_executable(roblox_lua_app_restart_test
  roblox_lua_app_restart_test.cc
)
target_link_libraries(roblox_lua_app_restart_test PRIVATE
  Mocktail::ExperienceRuntime
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_lua_app_restart_test)

add_executable(roblox_game_session_native_adapter_test
  roblox_game_session_native_adapter_test.cc
)
target_link_libraries(roblox_game_session_native_adapter_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_game_session_native_adapter_test)

add_executable(roblox_experience_launch_bridge_test
  roblox_experience_launch_bridge_test.cc
)
target_link_libraries(roblox_experience_launch_bridge_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_experience_launch_bridge_test)

add_executable(roblox_web_view_bridge_test
  roblox_web_view_bridge_test.cc
)
target_link_libraries(roblox_web_view_bridge_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_web_view_bridge_test)

add_executable(desktop_notification_test desktop_notification_test.cc)
target_link_libraries(desktop_notification_test PRIVATE
  Mocktail::Runtime
  PkgConfig::GIO
  GTest::gtest_main
)
mocktail_apply_compile_options(desktop_notification_test)

add_executable(roblox_store_purchase_test roblox_store_purchase_test.cc)
target_link_libraries(roblox_store_purchase_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_store_purchase_test)

add_executable(roblox_permissions_bridge_test roblox_permissions_bridge_test.cc)
target_link_libraries(roblox_permissions_bridge_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_permissions_bridge_test)

add_executable(roblox_haptic_protocol_bridge_test roblox_haptic_protocol_bridge_test.cc)
target_link_libraries(roblox_haptic_protocol_bridge_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_haptic_protocol_bridge_test)

add_executable(roblox_app_storage_test roblox_app_storage_test.cc)
target_link_libraries(roblox_app_storage_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_app_storage_test)

add_executable(roblox_cookie_jar_test roblox_cookie_jar_test.cc)
target_link_libraries(roblox_cookie_jar_test PRIVATE
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_cookie_jar_test)

add_executable(roblox_account_bridge_test roblox_account_bridge_test.cc)
target_link_libraries(roblox_account_bridge_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_account_bridge_test)

add_executable(roblox_browser_service_bridge_test
  roblox_browser_service_bridge_test.cc
)
target_link_libraries(roblox_browser_service_bridge_test PRIVATE
  Mocktail::LegacyJni
  Mocktail::Runtime
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_browser_service_bridge_test)

add_executable(roblox_fresh_game_launch_controller_test
  roblox_fresh_game_launch_controller_test.cc
)
target_link_libraries(roblox_fresh_game_launch_controller_test PRIVATE
  Mocktail::ExperienceRuntime
  Mocktail::LegacyJni
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_fresh_game_launch_controller_test)

add_executable(roblox_experience_composition_test
  roblox_experience_composition_test.cc
)
target_link_libraries(roblox_experience_composition_test PRIVATE
  Mocktail::ExperienceRuntime
  Mocktail::LegacyJni
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(roblox_experience_composition_test)

add_executable(jnivm_message_bus_test
  jnivm_message_bus_test.cc
)
target_link_libraries(jnivm_message_bus_test PRIVATE
  Mocktail::LegacyJni
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(jnivm_message_bus_test)

add_executable(jnivm_experience_lifecycle_test
  jnivm_experience_lifecycle_test.cc
)
target_link_libraries(jnivm_experience_lifecycle_test PRIVATE
  Mocktail::LegacyJni
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(jnivm_experience_lifecycle_test)

add_executable(jnivm_native_text_box_info_test
  jnivm_native_text_box_info_test.cc
)
target_link_libraries(jnivm_native_text_box_info_test PRIVATE
  Mocktail::LegacyJni
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(jnivm_native_text_box_info_test)

add_executable(jnivm_webrtc_audio_manager_test
  jnivm_webrtc_audio_manager_test.cc
)
target_link_libraries(jnivm_webrtc_audio_manager_test PRIVATE
  Mocktail::LegacyJni
  GTest::gtest_main
)
mocktail_apply_compile_options(jnivm_webrtc_audio_manager_test)

add_executable(vulkan_present_observer_test
  vulkan_present_observer_test.cc
)
target_link_libraries(vulkan_present_observer_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(vulkan_present_observer_test)

add_executable(input_pump_pacer_test
  input_pump_pacer_test.cc
)
target_link_libraries(input_pump_pacer_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(input_pump_pacer_test)

add_executable(nightcap_stall_report_test
  nightcap_stall_report_test.cc
)
target_link_libraries(nightcap_stall_report_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(nightcap_stall_report_test)

add_executable(input_pump_pacing_runtime_test
  input_pump_pacing_runtime_test.cc
)
target_link_libraries(input_pump_pacing_runtime_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(input_pump_pacing_runtime_test)

add_executable(vulkan_surface_recovery_gate_test
  vulkan_surface_recovery_gate_test.cc
)
target_link_libraries(vulkan_surface_recovery_gate_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(vulkan_surface_recovery_gate_test)

add_executable(host_surface_commit_gate_test
  host_surface_commit_gate_test.cc
)
target_link_libraries(host_surface_commit_gate_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(host_surface_commit_gate_test)

add_executable(vulkan_present_progress_gate_test
  vulkan_present_progress_gate_test.cc
)
target_link_libraries(vulkan_present_progress_gate_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(vulkan_present_progress_gate_test)

if(NOT TARGET PkgConfig::LIBPLACEBO)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBPLACEBO REQUIRED IMPORTED_TARGET libplacebo)
endif()
add_executable(vulkan_text_overlay_compositor_test
  vulkan_text_overlay_compositor_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_text_overlay_compositor.cc
)
# The compositor finds the overlay through dlsym.
set_target_properties(vulkan_text_overlay_compositor_test PROPERTIES
  ENABLE_EXPORTS ON)
target_link_libraries(vulkan_text_overlay_compositor_test PRIVATE
  Nightcap::Overlay
  Mocktail::SdlVulkanWsi
  PkgConfig::LIBPLACEBO
  GTest::gtest_main
  ${CMAKE_DL_LIBS}
)
mocktail_apply_compile_options(vulkan_text_overlay_compositor_test)

add_executable(etc2_decoder_test
  etc2_decoder_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_decoder.cc
)
target_include_directories(etc2_decoder_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(etc2_decoder_test PRIVATE GTest::gtest_main Threads::Threads)
mocktail_apply_compile_options(etc2_decoder_test)

add_executable(etc2_gpu_decoder_test
  etc2_gpu_decoder_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_gpu_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/bc_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_decoder.cc
)
target_include_directories(etc2_gpu_decoder_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(etc2_gpu_decoder_test PRIVATE GTest::gtest_main
  Threads::Threads dl)
mocktail_apply_compile_options(etc2_gpu_decoder_test)

add_executable(etc2_gpu_transcode_test
  etc2_gpu_transcode_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_gpu_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/bc_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/texture_override.cc
)
target_include_directories(etc2_gpu_transcode_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(etc2_gpu_transcode_test PRIVATE GTest::gtest_main
  Threads::Threads dl)
mocktail_apply_compile_options(etc2_gpu_transcode_test)

pkg_check_modules(LIBPNG REQUIRED IMPORTED_TARGET libpng)
target_link_libraries(etc2_gpu_transcode_test PRIVATE PkgConfig::LIBPNG)

add_executable(texture_override_test
  texture_override_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/texture_override.cc
)
target_include_directories(texture_override_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(texture_override_test PRIVATE GTest::gtest_main
  PkgConfig::LIBPNG)
mocktail_apply_compile_options(texture_override_test)

add_executable(texture_resample_test
  texture_resample_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/texture_override.cc
)
target_include_directories(texture_resample_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(texture_resample_test PRIVATE GTest::gtest_main
  PkgConfig::LIBPNG)
mocktail_apply_compile_options(texture_resample_test)

add_executable(chrome_trace_writer_test
  chrome_trace_writer_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/chrome_trace_writer.cc
)
target_include_directories(chrome_trace_writer_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(chrome_trace_writer_test PRIVATE GTest::gtest_main
  Threads::Threads nlohmann_json::nlohmann_json)
mocktail_apply_compile_options(chrome_trace_writer_test)

add_executable(vulkan_object_reuse_test
  vulkan_object_reuse_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_object_reuse.cc
)
target_include_directories(vulkan_object_reuse_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(vulkan_object_reuse_test PRIVATE GTest::gtest_main
  Vulkan::Headers)
mocktail_apply_compile_options(vulkan_object_reuse_test)

add_executable(swapchain_retirement_test
  swapchain_retirement_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/swapchain_retirement.cc
)
target_include_directories(swapchain_retirement_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(swapchain_retirement_test PRIVATE GTest::gtest_main
  Vulkan::Headers)
mocktail_apply_compile_options(swapchain_retirement_test)

add_executable(deferred_teardown_test
  deferred_teardown_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/deferred_teardown.cc
)
target_include_directories(deferred_teardown_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(deferred_teardown_test PRIVATE GTest::gtest_main
  Threads::Threads)
mocktail_apply_compile_options(deferred_teardown_test)

add_executable(log_redaction_test
  log_redaction_test.cc
  ${PROJECT_SOURCE_DIR}/src/platform/log_redaction.cc
)
target_include_directories(log_redaction_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(log_redaction_test PRIVATE GTest::gtest_main)
mocktail_apply_compile_options(log_redaction_test)

add_library(vulkan_driver_pin_fixture SHARED vulkan_driver_pin_fixture.cc)

add_executable(vulkan_driver_pin_test
  vulkan_driver_pin_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_driver_pin.cc
)
target_include_directories(vulkan_driver_pin_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(vulkan_driver_pin_test PRIVATE GTest::gtest_main
  ${CMAKE_DL_LIBS})
target_compile_definitions(vulkan_driver_pin_test PRIVATE
  "MOCKTAIL_TEST_PIN_FIXTURE=\"$<TARGET_FILE:vulkan_driver_pin_fixture>\""
)
add_dependencies(vulkan_driver_pin_test vulkan_driver_pin_fixture)
mocktail_apply_compile_options(vulkan_driver_pin_test)

add_executable(vulkan_etc2_emulation_test
  vulkan_etc2_emulation_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_etc2_emulation.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_etc2_policy.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/chrome_trace_writer.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_gpu_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/bc_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/texture_override.cc
)
target_include_directories(vulkan_etc2_emulation_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(vulkan_etc2_emulation_test PRIVATE GTest::gtest_main
  Threads::Threads PkgConfig::LIBPNG)
mocktail_apply_compile_options(vulkan_etc2_emulation_test)

add_executable(vulkan_etc2_gpu_emulation_test
  vulkan_etc2_gpu_emulation_test.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_etc2_emulation.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/vulkan_etc2_policy.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/chrome_trace_writer.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/etc2_gpu_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/bc_decoder.cc
  ${PROJECT_SOURCE_DIR}/src/graphics/texture_override.cc
)
target_include_directories(vulkan_etc2_gpu_emulation_test PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(vulkan_etc2_gpu_emulation_test PRIVATE
  GTest::gtest_main Threads::Threads PkgConfig::LIBPNG dl)
mocktail_apply_compile_options(vulkan_etc2_gpu_emulation_test)

add_executable(video_driver_policy_test
  video_driver_policy_test.cc
)
target_link_libraries(video_driver_policy_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(video_driver_policy_test)

add_executable(window_surface_lifecycle_test
  window_surface_lifecycle_test.cc
)
target_link_libraries(window_surface_lifecycle_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(window_surface_lifecycle_test)

add_executable(window_creation_policy_test
  window_creation_policy_test.cc
)
target_link_libraries(window_creation_policy_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(window_creation_policy_test)

add_executable(guest_lua_app_surface_recovery_test
  guest_lua_app_surface_recovery_test.cc
)
target_link_libraries(guest_lua_app_surface_recovery_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(guest_lua_app_surface_recovery_test)

add_executable(window_game_surface_bridge_test
  window_game_surface_bridge_test.cc
)
target_link_libraries(window_game_surface_bridge_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(window_game_surface_bridge_test)

add_executable(window_resize_readiness_gate_test
  window_resize_readiness_gate_test.cc
)
target_link_libraries(window_resize_readiness_gate_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(window_resize_readiness_gate_test)

add_executable(window_fullscreen_request_gate_test
  window_fullscreen_request_gate_test.cc
)
target_link_libraries(window_fullscreen_request_gate_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(window_fullscreen_request_gate_test)

add_executable(window_state_store_test
  window_state_store_test.cc
)
target_link_libraries(window_state_store_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(window_state_store_test)

add_executable(roblox_fullscreen_menu_request_gate_test
  roblox_fullscreen_menu_request_gate_test.cc
)
target_link_libraries(roblox_fullscreen_menu_request_gate_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(roblox_fullscreen_menu_request_gate_test)

add_executable(roblox_fullscreen_runtime_bridge_test
  roblox_fullscreen_runtime_bridge_test.cc
)
target_link_libraries(roblox_fullscreen_runtime_bridge_test PRIVATE
  mocktail_roblox_fullscreen_runtime
  GTest::gtest_main
)
target_include_directories(roblox_fullscreen_runtime_bridge_test PRIVATE
  ${PROJECT_SOURCE_DIR}/src
)
mocktail_apply_compile_options(roblox_fullscreen_runtime_bridge_test)

add_executable(roblox_output_device_bridge_test
  roblox_output_device_bridge_test.cc
)
target_link_libraries(roblox_output_device_bridge_test PRIVATE
  mocktail_roblox_output_device_runtime
  GTest::gtest_main
)
target_include_directories(roblox_output_device_bridge_test PRIVATE
  ${PROJECT_SOURCE_DIR}/src
)
mocktail_apply_compile_options(roblox_output_device_bridge_test)

add_executable(window_text_input_owner_test
  window_text_input_owner_test.cc
)
target_link_libraries(window_text_input_owner_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(window_text_input_owner_test)

add_executable(nightcap_overlay_input_test nightcap_overlay_input_test.cc)
target_link_libraries(nightcap_overlay_input_test PRIVATE
  mocktail_window
  Nightcap::Overlay
  GTest::gtest_main
)
mocktail_apply_compile_options(nightcap_overlay_input_test)
gtest_discover_tests(nightcap_overlay_input_test)

add_executable(window_pointer_capture_owner_test
  window_pointer_capture_owner_test.cc
)
target_link_libraries(window_pointer_capture_owner_test PRIVATE
  mocktail_window
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(window_pointer_capture_owner_test)

find_package(X11 QUIET)
find_program(MOCKTAIL_TEST_XVFB Xvfb)
if(X11_FOUND AND X11_Xtst_FOUND AND MOCKTAIL_TEST_XVFB AND
   MOCKTAIL_TEST_PYTHON AND NOT CMAKE_CROSSCOMPILING)
  add_executable(window_pointer_capture_sdl_test
    window_pointer_capture_sdl_test.cc
  )
  target_link_libraries(window_pointer_capture_sdl_test PRIVATE
    mocktail_window
    SDL3::SDL3
    GTest::gtest_main
    Threads::Threads
    X11::X11
    X11::Xtst
  )
  mocktail_apply_compile_options(window_pointer_capture_sdl_test)
  add_test(NAME WindowPointerCaptureSdlTest.X11
    COMMAND ${MOCKTAIL_TEST_PYTHON} -B
      ${CMAKE_CURRENT_SOURCE_DIR}/run_xvfb_pointer_test.py
      ${MOCKTAIL_TEST_XVFB} $<TARGET_FILE:window_pointer_capture_sdl_test>)
  set_tests_properties(WindowPointerCaptureSdlTest.X11 PROPERTIES TIMEOUT 60)
endif()

add_executable(right_drag_motion_trace_test
  right_drag_motion_trace_test.cc
)
target_link_libraries(right_drag_motion_trace_test PRIVATE
  mocktail_window
  GTest::gtest_main
)
mocktail_apply_compile_options(right_drag_motion_trace_test)

add_executable(roblox_text_input_jni_bridge_test
  roblox_text_input_jni_bridge_test.cc
)
target_link_libraries(roblox_text_input_jni_bridge_test PRIVATE
  Mocktail::LegacyJni
  mocktail_legacy_runtime
  GTest::gtest_main
  Threads::Threads
)
target_include_directories(roblox_text_input_jni_bridge_test PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/src
)
mocktail_apply_compile_options(roblox_text_input_jni_bridge_test)

add_executable(auth_service_test auth_service_test.cc)
target_link_libraries(auth_service_test PRIVATE
  Mocktail::Services
  GTest::gtest_main
)

add_executable(auth_runtime_composition_test
  auth_runtime_composition_test.cc
)
target_link_libraries(auth_runtime_composition_test PRIVATE
  Mocktail::AuthRuntimeComposition
  GTest::gtest_main
)
mocktail_apply_compile_options(auth_runtime_composition_test)
add_dependencies(auth_runtime_composition_test mocktail_cookie_helper)
if(LIBSECRET_FOUND)
  target_compile_definitions(auth_runtime_composition_test PRIVATE
    MOCKTAIL_TEST_LIBSECRET=1)
endif()

add_executable(client_settings_service_test client_settings_service_test.cc)
target_link_libraries(client_settings_service_test PRIVATE
  Mocktail::Services
  GTest::gtest_main
)

add_executable(elf_build_id_test elf_build_id_test.cc)
target_link_libraries(elf_build_id_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
target_compile_definitions(elf_build_id_test PRIVATE
  "NIGHTCAP_RUNTIME_BINARY=\"$<TARGET_FILE:mocktail>\""
)
add_dependencies(elf_build_id_test mocktail)

add_executable(web_view_protocol_contract_test
  web_view_protocol_contract_test.cc
)
target_link_libraries(web_view_protocol_contract_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
mocktail_apply_compile_options(web_view_protocol_contract_test)

add_executable(build_profile_test build_profile_test.cc)
target_link_libraries(build_profile_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
target_compile_definitions(build_profile_test PRIVATE
  MOCKTAIL_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)

add_library(host_abi_profile_fixture SHARED host_abi_profile_fixture.cc)
set_target_properties(host_abi_profile_fixture PROPERTIES
  CXX_VISIBILITY_PRESET default
  VISIBILITY_INLINES_HIDDEN OFF
)
mocktail_apply_compile_options(host_abi_profile_fixture)

# The same fixture under Roblox 2.736.1408's x86_64 Build ID, which is retired.
add_library(host_abi_retired_fixture SHARED host_abi_profile_fixture.cc)
set_target_properties(host_abi_retired_fixture PROPERTIES
  CXX_VISIBILITY_PRESET default
  VISIBILITY_INLINES_HIDDEN OFF
)
mocktail_apply_compile_options(host_abi_retired_fixture)
target_link_options(host_abi_retired_fixture PRIVATE
  -Wl,--build-id=0xade08266c67aee88ec9c1d00902150e1684dad3a
)

add_executable(host_abi_profile_test host_abi_profile_test.cc)
target_link_libraries(host_abi_profile_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
  ${CMAKE_DL_LIBS}
)
target_compile_definitions(host_abi_profile_test PRIVATE
  MOCKTAIL_HOST_ABI_FIXTURE_PATH="$<TARGET_FILE:host_abi_profile_fixture>"
  MOCKTAIL_HOST_ABI_RETIRED_FIXTURE_PATH="$<TARGET_FILE:host_abi_retired_fixture>"
  MOCKTAIL_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
add_dependencies(host_abi_profile_test host_abi_profile_fixture
  host_abi_retired_fixture
)

add_executable(file_digest_record_test
  file_digest_record_test.cc
)
target_link_libraries(file_digest_record_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
gtest_discover_tests(file_digest_record_test)

add_executable(payload_compatibility_host_abi_gate_test
  payload_compatibility_host_abi_gate_test.cc
)
target_link_libraries(payload_compatibility_host_abi_gate_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)
target_compile_definitions(payload_compatibility_host_abi_gate_test PRIVATE
  MOCKTAIL_HOST_ABI_FIXTURE_PATH="$<TARGET_FILE:host_abi_profile_fixture>"
)
add_dependencies(payload_compatibility_host_abi_gate_test
  host_abi_profile_fixture
)

add_executable(host_abi_experiment_test host_abi_experiment_test.cc)
target_link_libraries(host_abi_experiment_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)

add_executable(bionic_pthread_key_runtime_test
  bionic_pthread_key_runtime_test.cc
)
target_link_libraries(bionic_pthread_key_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
  Threads::Threads
)

add_executable(bionic_atfork_runtime_test
  bionic_atfork_runtime_test.cc
)
target_link_libraries(bionic_atfork_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
  Threads::Threads
)

add_executable(bionic_dns_runtime_test
  bionic_dns_runtime_test.cc
)
target_link_libraries(bionic_dns_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)

add_executable(bionic_host_libc_runtime_test
  bionic_host_libc_runtime_test.cc
)
target_link_libraries(bionic_host_libc_runtime_test PRIVATE
  Mocktail::Compat
  Mocktail::BionicStdio
  libc_shim
  GTest::gtest_main
  Threads::Threads
)

add_executable(bionic_large_file_runtime_test
  bionic_large_file_runtime_test.cc
)
target_link_libraries(bionic_large_file_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)

add_executable(bionic_pthread_create_runtime_test
  bionic_pthread_create_runtime_test.cc
)
target_link_libraries(bionic_pthread_create_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
  Threads::Threads
)
target_link_options(bionic_pthread_create_runtime_test PRIVATE
  "-Wl,--wrap=pthread_create"
  "-Wl,--wrap=pthread_setschedparam"
  "-Wl,--wrap=sched_setscheduler"
)

add_executable(bionic_sysconf_test bionic_sysconf_test.cc)
target_link_libraries(bionic_sysconf_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)

add_executable(bionic_signal_runtime_test bionic_signal_runtime_test.cc)
target_link_libraries(bionic_signal_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)

add_executable(crash_reporter_test crash_reporter_test.cc)
target_link_libraries(crash_reporter_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
)

add_executable(bionic_semaphore_runtime_test
  bionic_semaphore_runtime_test.cc
)

add_executable(bionic_rwlock_runtime_test bionic_rwlock_runtime_test.cc)
target_link_libraries(bionic_rwlock_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
  Threads::Threads
)
target_link_libraries(bionic_semaphore_runtime_test PRIVATE
  Mocktail::Compat
  GTest::gtest_main
  Threads::Threads
)

add_executable(bionic_abi_exports_test bionic_abi_exports_test.cc)
target_link_libraries(bionic_abi_exports_test PRIVATE
  mocktail_bionic_abi_exports
  GTest::gtest_main
  Threads::Threads
)
mocktail_apply_compile_options(bionic_abi_exports_test)

add_executable(bionic_stdio_runtime_test bionic_stdio_runtime_test.cc)
target_link_libraries(bionic_stdio_runtime_test PRIVATE
  Mocktail::BionicStdio
  GTest::gtest_main
)
mocktail_apply_compile_options(bionic_stdio_runtime_test)

# A tiny ELF with a valid, unknown GNU Build ID. Its constructor
# aborts, proving the compatibility gate exits before any native loading.
add_library(unknown_roblox_fixture SHARED
  fixtures/unknown_roblox_fixture.cc
)
set_target_properties(unknown_roblox_fixture PROPERTIES
  PREFIX ""
  OUTPUT_NAME "unknown_roblox_fixture"
)
target_link_options(unknown_roblox_fixture PRIVATE -Wl,--build-id=sha1)
add_test(
  NAME CompatibilityGateTest.UnknownBuildFailsBeforeNativeLoad
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/compatibility_gate_test.sh
          $<TARGET_FILE:mocktail>
          $<TARGET_FILE:unknown_roblox_fixture>
          ${PROJECT_SOURCE_DIR}/config/roblox_compatibility.json
)
set_tests_properties(
  CompatibilityGateTest.UnknownBuildFailsBeforeNativeLoad
  PROPERTIES RESOURCE_LOCK mocktail_current_user_instance
)

add_executable(libc_shim_test
  libc_shim_test.cc
)
target_link_libraries(libc_shim_test PRIVATE
  libc_shim
  GTest::gtest_main
)

add_executable(host_ca_bundle_test
  host_ca_bundle_test.cc
)
target_include_directories(host_ca_bundle_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(host_ca_bundle_test PRIVATE GTest::gtest_main)

add_executable(linuxulator_alsa_test
  linuxulator_alsa_test.cc
)
target_link_libraries(linuxulator_alsa_test PRIVATE
  mocktail_runtime
  GTest::gtest_main
)

add_executable(linuxulator_home_test
  linuxulator_home_test.cc
)
target_link_libraries(linuxulator_home_test PRIVATE
  mocktail_runtime
  GTest::gtest_main
)

add_executable(asset_manager_test
  asset_manager_test.cc
)
target_link_libraries(asset_manager_test PRIVATE
  stub_android
  GTest::gtest_main
)

add_executable(android_looper_test
  android_looper_test.cc
)
target_link_libraries(android_looper_test PRIVATE
  stub_android
  GTest::gtest_main
  Threads::Threads
)

add_executable(android_native_window_test
  android_native_window_test.cc
)
target_link_libraries(android_native_window_test PRIVATE
  stub_android
  GTest::gtest_main
)

add_executable(headless_graphics_test
  headless_graphics_test.cc
)
target_link_libraries(headless_graphics_test PRIVATE
  stub_egl
  stub_glesv2
  GTest::gtest_main
)

include(GoogleTest)
gtest_discover_tests(roblox_vr_device_bridge_test)
gtest_discover_tests(roblox_vr_address_resolver_test)
gtest_discover_tests(vr_evidence_layer_test)
gtest_discover_tests(vr_mirror_test)
gtest_discover_tests(vr_pose_math_test)
gtest_discover_tests(xr_controller_test)
gtest_discover_tests(virtual_keyboard_test)
gtest_discover_tests(jnivm_test)
gtest_discover_tests(jnivm_fields_test)
gtest_discover_tests(jnivm_fmod_write_allocation_test)
gtest_discover_tests(runtime_config_test)
gtest_discover_tests(runtime_config_editor_test)
gtest_discover_tests(runtime_config_store_test)
gtest_discover_tests(settings_model_test)
gtest_discover_tests(cursor_slots_test)
gtest_discover_tests(sound_slots_test)
gtest_discover_tests(fflag_presets_test)
gtest_discover_tests(runtime_config_file_test)
gtest_discover_tests(payload_update_preflight_test)
gtest_discover_tests(apk_provider_test)
gtest_discover_tests(pinned_apk_provider_test)
gtest_discover_tests(native_update_test)
gtest_discover_tests(roblox_update_offer_test)
gtest_discover_tests(compatibility_catalog_test)
gtest_discover_tests(support_bundle_runtime_test)
gtest_discover_tests(vulkan_icd_selection_test)
gtest_discover_tests(session_log_test)
gtest_discover_tests(failure_dialog_test)
gtest_discover_tests(jni_onload_watchdog_test)
gtest_discover_tests(settings_launcher_test)
gtest_discover_tests(frame_rate_policy_test)
gtest_discover_tests(performance_policy_test)
gtest_discover_tests(texture_memory_policy_test)
gtest_discover_tests(device_memory_profile_test)
gtest_discover_tests(display_size_test)
gtest_discover_tests(vulkan_loader_adapter_test)
gtest_discover_tests(http_client_policy_test)
gtest_discover_tests(http_client_spin_guard_test)
gtest_discover_tests(crash_report_policy_test)
gtest_discover_tests(game_mode_test)
gtest_discover_tests(game_mode_link_namespace_test PROPERTIES
  ENVIRONMENT
    "LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/game_mode_namespace_fixture"
)
gtest_discover_tests(memory_limit_test)
gtest_discover_tests(runtime_paths_test)
gtest_discover_tests(asset_overlay_names_test)
gtest_discover_tests(custom_font_test)
gtest_discover_tests(roblox_cursor_hook_test)
gtest_discover_tests(roblox_http_failure_body_hook_test)
gtest_discover_tests(roblox_small_texture_hook_test)
gtest_discover_tests(roblox_mouse_behavior_query_test)
gtest_discover_tests(cursor_picture_source_test)
gtest_discover_tests(running_instance_test)
gtest_discover_tests(roblox_cache_test)
gtest_discover_tests(android_device_id_test)
gtest_discover_tests(ca_bundle_client_settings_test)
gtest_discover_tests(appimage_menu_entry_test)
gtest_discover_tests(launch_program_test)
gtest_discover_tests(single_instance_lock_test)
gtest_discover_tests(supported_launch_policy_test)
gtest_discover_tests(process_launch_policy_test)
gtest_discover_tests(platform_cache_migration_test)
gtest_discover_tests(roblox_desktop_app_policy_test)
gtest_discover_tests(browser_tracker_service_test)
gtest_discover_tests(command_line_test)
gtest_discover_tests(roblox_launch_uri_test)
gtest_discover_tests(external_launch_broker_test)
gtest_discover_tests(engine_pump_rest_test)
gtest_discover_tests(webview_helper_launcher_test)
gtest_discover_tests(webview_helper_policy_test)
gtest_discover_tests(webview_roblox_cookie_test)
gtest_discover_tests(game_session_coordinator_test)
gtest_discover_tests(owned_pthread_test)
gtest_discover_tests(roblox_capability_resolver_test)
gtest_discover_tests(roblox_app_lifecycle_test)
gtest_discover_tests(roblox_lua_app_restart_test)
gtest_discover_tests(roblox_game_session_native_adapter_test)
gtest_discover_tests(roblox_experience_launch_bridge_test)
gtest_discover_tests(roblox_web_view_bridge_test)
gtest_discover_tests(roblox_store_purchase_test)
gtest_discover_tests(desktop_notification_test)
gtest_discover_tests(roblox_permissions_bridge_test)
gtest_discover_tests(roblox_haptic_protocol_bridge_test)
gtest_discover_tests(roblox_app_storage_test)
gtest_discover_tests(roblox_cookie_jar_test)
gtest_discover_tests(roblox_account_bridge_test)
gtest_discover_tests(roblox_browser_service_bridge_test)
gtest_discover_tests(roblox_fresh_game_launch_controller_test)
gtest_discover_tests(roblox_experience_composition_test)
gtest_discover_tests(jnivm_message_bus_test)
gtest_discover_tests(jnivm_experience_lifecycle_test)
gtest_discover_tests(jnivm_native_text_box_info_test)
gtest_discover_tests(jnivm_webrtc_audio_manager_test)
gtest_discover_tests(vulkan_present_observer_test)
gtest_discover_tests(input_pump_pacer_test)
gtest_discover_tests(nightcap_stall_report_test)
gtest_discover_tests(input_pump_pacing_runtime_test
  PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
gtest_discover_tests(vulkan_surface_recovery_gate_test)
gtest_discover_tests(host_surface_commit_gate_test)
gtest_discover_tests(vulkan_present_progress_gate_test)
gtest_discover_tests(vulkan_text_overlay_compositor_test)
gtest_discover_tests(etc2_decoder_test)
gtest_discover_tests(etc2_gpu_decoder_test)
gtest_discover_tests(etc2_gpu_transcode_test)
gtest_discover_tests(texture_override_test)
if(MOCKTAIL_MEDIANDK_FFMPEG)
  add_executable(mediandk_decoder_test mediandk_decoder_test.cc)
  target_compile_definitions(mediandk_decoder_test PRIVATE
    MOCKTAIL_MEDIA_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media")
  target_include_directories(mediandk_decoder_test PRIVATE
    ${MOCKTAIL_FFMPEG_INCLUDE_DIRS})
  target_link_libraries(mediandk_decoder_test PRIVATE GTest::gtest_main
    stub_mediandk ${CMAKE_DL_LIBS})
  mocktail_apply_compile_options(mediandk_decoder_test)
  gtest_discover_tests(mediandk_decoder_test)
endif()
gtest_discover_tests(texture_resample_test)
gtest_discover_tests(chrome_trace_writer_test)
gtest_discover_tests(vulkan_etc2_emulation_test)
gtest_discover_tests(vulkan_etc2_gpu_emulation_test)
gtest_discover_tests(deferred_teardown_test)
gtest_discover_tests(swapchain_retirement_test)
gtest_discover_tests(vulkan_object_reuse_test)
gtest_discover_tests(log_redaction_test)
gtest_discover_tests(vulkan_driver_pin_test)
gtest_discover_tests(video_driver_policy_test)
gtest_discover_tests(window_surface_lifecycle_test)
gtest_discover_tests(window_creation_policy_test)
gtest_discover_tests(window_game_surface_bridge_test)
gtest_discover_tests(guest_lua_app_surface_recovery_test)
gtest_discover_tests(window_resize_readiness_gate_test)
gtest_discover_tests(window_fullscreen_request_gate_test)
gtest_discover_tests(window_state_store_test)
gtest_discover_tests(roblox_fullscreen_menu_request_gate_test)
gtest_discover_tests(roblox_fullscreen_runtime_bridge_test)
gtest_discover_tests(server_info_test)
gtest_discover_tests(https_json_test)
gtest_discover_tests(roblox_share_link_test)
gtest_discover_tests(server_status_test)
gtest_discover_tests(bionic_datagram_observer_test)
gtest_discover_tests(bionic_local_proxy_test)
gtest_discover_tests(android_log_observer_test)
gtest_discover_tests(roblox_output_device_bridge_test)
gtest_discover_tests(window_text_input_owner_test)
gtest_discover_tests(window_pointer_capture_owner_test)
gtest_discover_tests(right_drag_motion_trace_test)
gtest_discover_tests(roblox_text_input_jni_bridge_test)
gtest_discover_tests(auth_service_test)
gtest_discover_tests(auth_runtime_composition_test)
gtest_discover_tests(client_settings_service_test)
gtest_discover_tests(elf_build_id_test)
gtest_discover_tests(web_view_protocol_contract_test)
gtest_discover_tests(build_profile_test)
gtest_discover_tests(host_abi_profile_test)
gtest_discover_tests(payload_compatibility_host_abi_gate_test)
gtest_discover_tests(host_abi_experiment_test)
gtest_discover_tests(bionic_pthread_key_runtime_test)
gtest_discover_tests(bionic_atfork_runtime_test)
gtest_discover_tests(bionic_dns_runtime_test)
gtest_discover_tests(bionic_host_libc_runtime_test)
gtest_discover_tests(bionic_large_file_runtime_test)
gtest_discover_tests(bionic_pthread_create_runtime_test)
gtest_discover_tests(bionic_sysconf_test)
gtest_discover_tests(bionic_signal_runtime_test)
gtest_discover_tests(crash_reporter_test)
gtest_discover_tests(bionic_semaphore_runtime_test)
gtest_discover_tests(bionic_rwlock_runtime_test)
gtest_discover_tests(bionic_abi_exports_test)
gtest_discover_tests(bionic_stdio_runtime_test)

gtest_discover_tests(libc_shim_test)
gtest_discover_tests(host_ca_bundle_test)
gtest_discover_tests(linuxulator_alsa_test)
gtest_discover_tests(linuxulator_home_test)
gtest_discover_tests(discord_rpc_test)
gtest_discover_tests(asset_manager_test)
gtest_discover_tests(android_looper_test)
gtest_discover_tests(android_native_window_test)
gtest_discover_tests(headless_graphics_test)

add_executable(linker_registry_test
  linker_registry_test.cc
)
target_link_libraries(linker_registry_test PRIVATE
  mocktail_linker
  GTest::gtest_main
)
gtest_discover_tests(linker_registry_test)

add_test(
  NAME AppImageAppRunTest.ResolvesCanonicalBundleRoot
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/appimage_apprun_test.sh
          ${CMAKE_SOURCE_DIR}/packaging/AppRun
)

add_test(
  NAME AnyLinuxDependenciesTest.RollingAssetsAreVerified
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/anylinux_dependencies_test.sh
          ${CMAKE_SOURCE_DIR}
)

add_test(
  NAME AnyLinuxPackagingTest.RelocatedRuntimePaths
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/anylinux_packaging_test.sh
          ${CMAKE_SOURCE_DIR} ${CMAKE_CXX_COMPILER}
)

add_test(
  NAME UrlHandlerRegistrationTest.ExplicitPerUserDefault
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/url_handler_registration_test.sh
          ${CMAKE_SOURCE_DIR}/scripts/register_url_handler.sh
          ${CMAKE_SOURCE_DIR}/packaging/io.github.CoderDayton.nightcap.desktop
)

add_test(
  NAME UpstreamDependencyProvenanceTest.PinnedLayout
  COMMAND ${CMAKE_COMMAND}
          -DMOCKTAIL_SOURCE_DIR=${CMAKE_SOURCE_DIR}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/upstream_dependency_provenance_test.cmake
)

add_test(
  NAME RobloxSigningTrustTest.EveryBuildIsSignedByATrustedCertificate
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/roblox_signing_trust_test.sh
          ${CMAKE_SOURCE_DIR}/config/roblox_signing_certificates.json
          ${CMAKE_SOURCE_DIR}/config/roblox_compatibility.json
)

add_test(
  NAME MirrorArchivesTest.AddsOnlyVerifiedMirrorBuilds
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/mirror_archives_test.sh
          ${CMAKE_SOURCE_DIR}/scripts/add_mirror_archives.sh
)

add_test(
  NAME SharedDataSchemaTest.ReleasedBuildCanReadNightlyData
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/shared_data_schema_test.sh
          ${CMAKE_SOURCE_DIR}
)

add_test(
  NAME ApkDownloadStagingTest.StagesOnlyMatchingSplits
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/apk_download_staging_test.sh
          ${CMAKE_SOURCE_DIR}/scripts/fetch_roblox_apks.sh
)

add_test(
  NAME PayloadStoreScriptTest.StagesPromotesAndRollsBack
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/payload_store_test.sh
          ${CMAKE_SOURCE_DIR}/scripts/payload_store.sh
)

add_test(
  NAME SupportBundleTest.RedactsPrivateData
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/support_bundle_test.sh
          ${CMAKE_SOURCE_DIR}/scripts/collect_support_bundle.sh
          ${CMAKE_SOURCE_DIR}/scripts/real_bringup_smoke.sh
)

add_test(
  NAME PayloadSourceDriftTest.Script
  COMMAND ${Python3_EXECUTABLE} -B
          ${CMAKE_CURRENT_SOURCE_DIR}/check_payload_source_drift_test.py
)

add_test(
  NAME ProfileTraceSummaryTest.Script
  COMMAND ${Python3_EXECUTABLE} -B
          ${CMAKE_CURRENT_SOURCE_DIR}/summarize_profile_trace_test.py
)

execute_process(
  COMMAND ${Python3_EXECUTABLE} -c "import requests"
  RESULT_VARIABLE NIGHTCAP_PYTHON_REQUESTS_MISSING
  OUTPUT_QUIET ERROR_QUIET
)
if(NOT NIGHTCAP_PYTHON_REQUESTS_MISSING)
  add_test(
    NAME DirectApkpureProviderTest.Script
    COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/direct_apkpure_provider_test.py
  )
endif()

find_program(MOCKTAIL_PATCHELF_EXECUTABLE patchelf)
add_test(
  NAME StandaloneWebkitCacheTest.RelocatesAllLoaderNames
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/standalone_webkit_cache_test.sh
          ${CMAKE_SOURCE_DIR}
)
if(MOCKTAIL_BUILD_FREEBSD_SOCKET_HELPER AND MOCKTAIL_PATCHELF_EXECUTABLE)
  add_test(
    NAME PortablePackagingTest.RelocatableReadOnlyBundle
    COMMAND ${CMAKE_COMMAND} -E env
            MOCKTAIL_PORTABLE_TEST_BUILD_DIR=${CMAKE_BINARY_DIR}
            bash ${CMAKE_CURRENT_SOURCE_DIR}/portable_packaging_test.sh
  )
  # Copies and verifies a full JVM/WebKit bundle, unlike the unit tests.
  set_tests_properties(PortablePackagingTest.RelocatableReadOnlyBundle
    PROPERTIES TIMEOUT 600)
endif()

add_test(
  NAME ThinDependencyBootstrapTest.PackageManagersAndLaunch
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/thin_dependency_bootstrap_test.sh
)

add_test(
  NAME ReleaseBuildTest.SelectedLibcAndModeContract
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/release_build_contract_test.sh
          ${CMAKE_SOURCE_DIR}
          ${CMAKE_BINARY_DIR}
)

add_test(
  NAME ManagedPayloadBuildTest.NoManualApkOrSharedObject
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/managed_payload_build_contract_test.sh
          ${CMAKE_SOURCE_DIR}
)

add_test(
  NAME FlatpakPackagingTest.ReproducibleSandboxedBuild
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/flatpak_packaging_test.sh
          ${CMAKE_SOURCE_DIR}
)

add_test(
  NAME InstallScriptTest.InstallsOnlySignedReleases
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/install_script_test.sh
          ${CMAKE_SOURCE_DIR}
)

add_test(
  NAME NativePackagingTest.DistributionArtifacts
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/native_packaging_test.sh
          ${CMAKE_SOURCE_DIR}
)

if(MOCKTAIL_BUILD_FREEBSD_SOCKET_HELPER)
add_test(
  NAME SystemInstallTest.DynamicRuntimeLayout
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/system_install_test.sh
          ${CMAKE_BINARY_DIR}
)
endif()

if(MOCKTAIL_ENABLE_VR)
  add_executable(xr_actions_test vr/xr_actions_test.cc)
  target_link_libraries(xr_actions_test PRIVATE Mocktail::InputRuntime GTest::gtest_main)
  target_include_directories(xr_actions_test PRIVATE "${CMAKE_SOURCE_DIR}/third_party/OpenXR-SDK/include")
  gtest_discover_tests(xr_actions_test)
endif()
