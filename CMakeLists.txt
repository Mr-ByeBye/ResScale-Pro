cmake_minimum_required(VERSION 3.24)
project(ResScalePro VERSION 2026.12.9.2 LANGUAGES CXX RC)

foreach(part IN ITEMS MINOR PATCH TWEAK)
    set(version_${part} "${PROJECT_VERSION_${part}}")
    if(version_${part} LESS 10)
        set(version_${part} "0${version_${part}}")
    endif()
endforeach()
set(RESCALE_VERSION_TAG "v${PROJECT_VERSION_MAJOR}${version_MINOR}${version_PATCH}${version_TWEAK}")
set(RESCALE_FILE_VERSION "${PROJECT_VERSION_MAJOR}.${version_MINOR}.${version_PATCH}.${version_TWEAK}")
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(imgui
    URL https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.93.1
    URL_HASH SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_Declare(json
    URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
    URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(imgui json)

add_library(display STATIC src/display.cpp src/windows_display.cpp src/recovery.cpp)
target_compile_features(display PUBLIC cxx_std_20)
target_compile_definitions(display PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(display PUBLIC src)
target_link_libraries(display PUBLIC user32 PRIVATE shell32)
if(MSVC)
    target_compile_options(display PUBLIC /utf-8 /W4 /permissive-)
endif()

add_library(imgui_backend STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui_backend PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui_backend PRIVATE d3d11 dxgi)
if(MSVC)
    target_compile_options(imgui_backend PRIVATE /utf-8)
endif()

add_library(profile_logic STATIC src/profiles.cpp src/commands.cpp src/strings.cpp)
target_link_libraries(profile_logic PUBLIC display PRIVATE nlohmann_json::nlohmann_json shell32)

file(READ "${imgui_SOURCE_DIR}/LICENSE.txt" imgui_license)
file(READ "${json_SOURCE_DIR}/LICENSE.MIT" json_license)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/third-party-notices.txt"
    CONTENT "Dear ImGui\n=========\n@imgui_license@\nnlohmann/json\n=============\n@json_license@" @ONLY)
configure_file(src/rescale.rc.in rescale.rc @ONLY)
configure_file(src/version.h.in version.h @ONLY)
add_executable(ResScale WIN32 src/main.cpp "${CMAKE_CURRENT_BINARY_DIR}/rescale.rc")
target_include_directories(ResScale PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(ResScale PRIVATE profile_logic imgui_backend d3d11 dxgi shell32)
install(TARGETS ResScale RUNTIME DESTINATION .)
target_compile_definitions(imgui_backend PUBLIC IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_DEMO_WINDOWS)

if(MSVC)
    foreach(target IN ITEMS display profile_logic imgui_backend ResScale)
        target_compile_options(${target} PRIVATE $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/O1;/GL;/Gy;/Gw>)
    endforeach()
    target_link_options(ResScale PRIVATE $<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF>)
endif()

option(BUILD_TESTING "Build display transaction tests" ON)
if(BUILD_TESTING)
    enable_testing()
    add_executable(display_tests tests/display_tests.cpp)
    target_link_libraries(display_tests PRIVATE profile_logic)
    if(MSVC)
        target_link_options(display_tests PRIVATE $<$<CONFIG:Release>:/LTCG>)
    endif()
    add_test(NAME display_transactions COMMAND display_tests)
endif()
