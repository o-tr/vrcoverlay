cmake_minimum_required(VERSION 3.22)
project(overlaysync VERSION 0.10.0 LANGUAGES C CXX)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/version.txt" CONTENT "${PROJECT_VERSION}\n")

# Use the same version for the Windows file properties and the release ZIP.
function(vrc_version target filename description)
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/${target}-version.rc")
    get_target_property(kind ${target} TYPE)
    set(original "${filename}.exe")
    set(filetype VFT_APP)
    if(kind STREQUAL "MODULE_LIBRARY")
        set(original "${filename}")
        set(filetype VFT_DLL)
    endif()
    configure_file(cmake/version.rc.in "${rc}" @ONLY)
    target_sources(${target} PRIVATE "${rc}")
endfunction()
# Local, source-only archive so QR support also builds offline.
set(ZX_SRC "${CMAKE_CURRENT_BINARY_DIR}/zxing-src-2.3.0")
set(ZX_ARCHIVE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/zxing-cpp-2.3.0-core.tar.gz")
if(NOT EXISTS "${ZX_SRC}/core/CMakeLists.txt" OR "${ZX_ARCHIVE}" IS_NEWER_THAN "${ZX_SRC}/extracted")
    file(ARCHIVE_EXTRACT INPUT "${ZX_ARCHIVE}" DESTINATION "${ZX_SRC}")
    file(TOUCH "${ZX_SRC}/extracted")
endif()
set(ZXING_WRITERS OLD)
set(ZXING_READERS ON)
set(BUILD_SHARED_LIBS OFF)
# WinRT source locations and ZXing errors embed compiler input paths.
# Map both the checkout and the extracted dependency tree in release builds.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" source_root)
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}" binary_root)
    add_compile_options(
        "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/experimental:deterministic>"
        "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/pathmap:${binary_root}=build>"
        "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/pathmap:${source_root}=.>")
endif()
add_subdirectory("${ZX_SRC}/core" zxing EXCLUDE_FROM_ALL)
if(MSVC)
    target_compile_options(ZXing PRIVATE /MP8)
endif()
target_compile_features(ZXing PRIVATE cxx_std_20)
add_library(qr-core STATIC direct-frame.cpp url-policy.cpp)
target_compile_features(qr-core PUBLIC cxx_std_20)
target_link_libraries(qr-core PUBLIC ZXing::ZXing)
add_executable(anchor-board board-main.cpp qr-webm.cpp)
target_link_libraries(anchor-board PRIVATE qr-core)
add_custom_target(playback-patterns
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:anchor-board>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/url-patterns.txt"
            "$<TARGET_FILE_DIR:anchor-board>/url-patterns.txt" VERBATIM)
add_dependencies(anchor-board playback-patterns)
add_library(anchor STATIC anchor.cpp fiducial.cpp board.cpp)
target_link_libraries(anchor PUBLIC qr-core)
target_include_directories(anchor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
enable_testing()
add_executable(anchor-tests tests/anchor-tests.cpp)
target_link_libraries(anchor-tests PRIVATE anchor)
add_test(NAME anchor-geometry COMMAND anchor-tests)
add_executable(url-policy-tests tests/url-policy-tests.cpp)
target_link_libraries(url-policy-tests PRIVATE anchor)
add_test(NAME url-policy COMMAND url-policy-tests)
if(NOT WIN32)
    return()
endif()
target_compile_definitions(anchor PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(anchor PRIVATE /utf-8 /EHsc /W4)
add_executable(preview-tests tests/preview-tests.cpp settings-window.cpp settings.rc cmake/utf8.manifest)
target_link_libraries(preview-tests PRIVATE anchor windowsapp)
target_compile_options(preview-tests PRIVATE /utf-8 /EHsc /W4)
add_test(NAME preview-login COMMAND preview-tests "${CMAKE_CURRENT_SOURCE_DIR}/url-patterns.txt")
add_executable(phase0 main.cpp settings-window.cpp settings.rc cmake/utf8.manifest)
add_dependencies(phase0 playback-patterns)
set_target_properties(phase0 PROPERTIES OUTPUT_NAME overlaysync)
set(WEBVIEW_SDK "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/build/native")
target_include_directories(phase0 SYSTEM PRIVATE "${WEBVIEW_SDK}/include")
target_include_directories(phase0 PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(phase0 PRIVATE "${WEBVIEW_SDK}/x64/WebView2LoaderStatic.lib" version shlwapi)
target_compile_features(phase0 PRIVATE cxx_std_20)
target_compile_options(phase0 PRIVATE /utf-8 /EHsc /W4)
# C++/WinRT otherwise embeds the SDK's absolute install paths in HRESULTs.
# Keep source locations available for local debugging.
target_compile_definitions(phase0 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    "$<$<CONFIG:Release>:WINRT_NO_SOURCE_LOCATION>")
target_link_libraries(phase0 PRIVATE windowsapp dwmapi ole32 oleaut32 d3d11 dxgi "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openvr_api.lib")
add_custom_command(TARGET phase0 POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openvr_api.dll" "${CMAKE_CURRENT_SOURCE_DIR}/vendor/LICENSE" "$<TARGET_FILE_DIR:phase0>")

add_custom_target(qr-transport-assets
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/tests/qr-transport"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qr-transport/index.html"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qr-transport/clock.mp4"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/showcase.html" "${CMAKE_CURRENT_SOURCE_DIR}/tests/sunset.mp4"
        "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/tests/qr-transport" VERBATIM)
add_dependencies(phase0 qr-transport-assets)
add_custom_command(TARGET phase0 POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/LICENSE.txt" "$<TARGET_FILE_DIR:phase0>/WebView2-LICENSE.txt")

add_executable(projection-replay EXCLUDE_FROM_ALL tests/projection-replay.cpp)
target_link_libraries(projection-replay PRIVATE anchor)
target_compile_options(projection-replay PRIVATE /utf-8 /EHsc /W4)
find_program(NODE_EXECUTABLE NAMES node)
if(NODE_EXECUTABLE)
    add_test(NAME sync-control COMMAND "${NODE_EXECUTABLE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/sync-control.test.mjs")
endif()
target_sources(phase0 PRIVATE tracking.cpp)
target_link_libraries(phase0 PRIVATE anchor d3dcompiler)
function(bundle_player_script file variable)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/playback/${file}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" script)
    # MSVC limits single wide literals to about 8K characters. Preserve
    # newlines (including those ending JS comments) in adjacent literals.
    string(REPLACE "\n" "\n)PLAYER\"\nLR\"PLAYER(" script "${script}")
    set(${variable} "${script}" PARENT_SCOPE)
endfunction()
bundle_player_script(media-session.js MEDIA_SESSION_JS)
bundle_player_script(netflix-catalogue.js NETFLIX_CATALOGUE_JS)
configure_file(cmake/media-script.h.in "${CMAKE_CURRENT_BINARY_DIR}/media-script.h" @ONLY)
add_executable(media-probe EXCLUDE_FROM_ALL tests/media-probe.cpp)
target_include_directories(media-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(media-probe SYSTEM PRIVATE "${WEBVIEW_SDK}/include")
target_compile_features(media-probe PRIVATE cxx_std_20)
target_compile_options(media-probe PRIVATE /utf-8 /EHsc /W4)
target_compile_definitions(media-probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(media-probe PRIVATE "${WEBVIEW_SDK}/x64/WebView2LoaderStatic.lib"
    windowsapp version shlwapi ole32 oleaut32 shell32)
add_custom_target(media-probe-assets
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/tests"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/media-controls.html" "${CMAKE_CURRENT_SOURCE_DIR}/tests/media-controls.mp4"
        "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/tests" VERBATIM)
add_dependencies(media-probe media-probe-assets qr-transport-assets)
add_custom_command(TARGET media-probe POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/LICENSE.txt" "$<TARGET_FILE_DIR:media-probe>/WebView2-LICENSE.txt")

# The SteamVR component uses only the public ReShade SDK. No headset
# driver is installed or selected by the distribution.
if(OVERLAYSYNC_RESHADE_SDK)
    add_library(scene-feed MODULE steamvr/scene-feed-addon.cpp)
    set_target_properties(scene-feed PROPERTIES SUFFIX ".addon64" OUTPUT_NAME OverlaySync)
    target_compile_features(scene-feed PRIVATE cxx_std_20)
    target_compile_definitions(scene-feed PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(scene-feed PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(scene-feed SYSTEM PRIVATE "${OVERLAYSYNC_RESHADE_SDK}")
    target_compile_options(scene-feed PRIVATE /utf-8 /EHsc /W4)
    target_link_libraries(scene-feed PRIVATE ole32)
    vrc_version(scene-feed OverlaySync.addon64 "OverlaySync SteamVR scene input")

    add_executable(steamvr-path installer/runtime.cpp cmake/utf8.manifest)
    target_compile_features(steamvr-path PRIVATE cxx_std_20)
    target_include_directories(steamvr-path PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(steamvr-path PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(steamvr-path PRIVATE /utf-8 /EHsc /W4)
    target_link_libraries(steamvr-path PRIVATE version "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openvr_api.lib")
    vrc_version(steamvr-path steamvr-path "OverlaySync SteamVR installation check")
    add_dependencies(steamvr-path phase0)
endif()

# Optional virtual headset used only by the isolated optical test.
if(OVERLAYSYNC_TEST_SDK)
    add_library(driver_sweep MODULE EXCLUDE_FROM_ALL tests/sweep-hmd.cpp)
    target_compile_features(driver_sweep PRIVATE cxx_std_20)
    target_compile_definitions(driver_sweep PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(driver_sweep PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(driver_sweep SYSTEM PRIVATE "${OVERLAYSYNC_TEST_SDK}")
    target_compile_options(driver_sweep PRIVATE /utf-8 /EHsc /W4)
    target_link_libraries(driver_sweep PRIVATE d3d11 dxgi)
endif()

add_executable(anchor-scene anchor-scene.cpp cmake/utf8.manifest)
target_compile_options(anchor-scene PRIVATE /utf-8 /EHsc /W4)
target_link_libraries(anchor-scene PRIVATE anchor d3d11 dxgi d3dcompiler "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openvr_api.lib")
vrc_version(phase0 overlaysync "OverlaySync")
vrc_version(anchor-scene anchor-scene "OverlaySync test scene")
vrc_version(anchor-board anchor-board "OverlaySync QR generator")
add_custom_command(TARGET anchor-scene POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openvr_api.dll" "${CMAKE_CURRENT_SOURCE_DIR}/vendor/LICENSE" "$<TARGET_FILE_DIR:anchor-scene>")
foreach(app phase0 anchor-scene anchor-board)
    add_custom_command(TARGET ${app} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/ZXing-LICENSE.txt" "${CMAKE_CURRENT_SOURCE_DIR}/vendor/ZXing-NOTICES.txt" "$<TARGET_FILE_DIR:${app}>")
endforeach()
