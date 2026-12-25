cmake_minimum_required(VERSION 3.16)
project(ntj-obs-vertical VERSION 0.1.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(NTJ_BUILD_PLUGIN "Build the OBS plugin (needs libobs)" ON)
option(NTJ_BUILD_TESTS "Build the unit tests" ON)
option(NTJ_BUILD_HEADLESS_TEST "Build the headless libobs test (Linux)" OFF)
# When libobs has no CMake package: its headers, and what to link. Windows (cross build): an import library made from obs.dll.
# macOS: the libobs of the OBS app itself.
set(NTJ_OBS_INCLUDE_DIR "" CACHE PATH "Directory with obs-module.h")
set(NTJ_OBS_IMPORT_LIB "" CACHE FILEPATH "Import library for obs.dll, or libobs of the macOS app")
set(NTJ_FRONTEND_INCLUDE_DIR "" CACHE PATH "Directory with obs-frontend-api.h")
set(NTJ_FRONTEND_IMPORT_LIB "" CACHE FILEPATH "Import library for obs-frontend-api.dll, or the dylib of the macOS app")

find_package(Threads REQUIRED)

# The NTJ Doctor (src/doctor, see docs/doctor.md). It is copied unchanged into the other NTJ plugins.
# doctor_core has no libobs calls; doctor_obs (below) is the part that talks to libobs.
# It knows Windows and Linux. What it asks macOS is in a file next to it, so that the copied files stay as they are.
if(APPLE)
  set(NTJ_DOCTOR_SYSINFO src/platform/doctor_sysinfo_mac.cpp)
else()
  set(NTJ_DOCTOR_SYSINFO src/doctor/sysinfo.cpp)
endif()
add_library(doctor_core STATIC
  src/doctor/json.cpp
  src/doctor/text.cpp
  src/doctor/section.cpp
  src/doctor/owner.cpp
  src/doctor/encoders.cpp
  src/doctor/estimate.cpp
  src/doctor/verdict.cpp
  src/doctor/measure_plan.cpp
  src/doctor/measure_store.cpp
  src/doctor/view.cpp
  ${NTJ_DOCTOR_SYSINFO})
target_include_directories(doctor_core PUBLIC src)
target_compile_options(doctor_core PRIVATE -Wall -Wextra)
if(NOT WIN32)
  # Each plugin has its own copy of the doctor; none may be taken for another one's.
  target_compile_options(doctor_core PRIVATE -fvisibility=hidden)
endif()
target_link_libraries(doctor_core PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(doctor_core PUBLIC advapi32)
endif()

add_library(ntj_vertical_core STATIC src/logic.cpp src/layout.cpp src/doctor_section.cpp src/dock/panel_text.cpp)
target_include_directories(ntj_vertical_core PUBLIC src)
target_compile_options(ntj_vertical_core PRIVATE -Wall -Wextra)
target_link_libraries(ntj_vertical_core PUBLIC Threads::Threads doctor_core)
if(WIN32)
  target_link_libraries(ntj_vertical_core PUBLIC ws2_32)
endif()

if(NTJ_BUILD_TESTS)
  enable_testing()
  add_executable(unit_tests tests/unit_tests.cpp)
  target_compile_options(unit_tests PRIVATE -Wall -Wextra)
  target_link_libraries(unit_tests PRIVATE ntj_vertical_core)
  add_test(NAME unit_tests COMMAND unit_tests)
  add_executable(panel_text_test src/dock/tests/panel_text_test.cpp)
  target_compile_options(panel_text_test PRIVATE -Wall -Wextra)
  target_link_libraries(panel_text_test PRIVATE ntj_vertical_core)
  add_test(NAME panel_text_test COMMAND panel_text_test)
  add_executable(platform_test tests/platform_test.cpp)
  target_compile_options(platform_test PRIVATE -Wall -Wextra)
  target_link_libraries(platform_test PRIVATE ntj_vertical_core)
  add_test(NAME platform_test COMMAND platform_test)
  add_executable(doctor_unit_tests tests/doctor_unit_tests.cpp)
  target_compile_options(doctor_unit_tests PRIVATE -Wall -Wextra)
  target_link_libraries(doctor_unit_tests PRIVATE ntj_vertical_core)
  add_test(NAME doctor_unit_tests COMMAND doctor_unit_tests)
endif()

if(NTJ_BUILD_PLUGIN OR NTJ_BUILD_HEADLESS_TEST)
  if(NTJ_OBS_INCLUDE_DIR AND NTJ_OBS_IMPORT_LIB)
    add_library(obs_for_plugin SHARED IMPORTED)
    set_target_properties(obs_for_plugin PROPERTIES
      IMPORTED_LOCATION "${NTJ_OBS_IMPORT_LIB}"
      IMPORTED_IMPLIB "${NTJ_OBS_IMPORT_LIB}"
      INTERFACE_INCLUDE_DIRECTORIES "${NTJ_OBS_INCLUDE_DIR}")
  else()
    find_package(libobs REQUIRED)
    find_package(obs-frontend-api REQUIRED)
    add_library(obs_core INTERFACE)
    target_link_libraries(obs_core INTERFACE OBS::libobs)
    add_library(obs_for_plugin INTERFACE)
    target_link_libraries(obs_for_plugin INTERFACE obs_core OBS::obs-frontend-api)
  endif()
  if(NTJ_OBS_INCLUDE_DIR AND NTJ_OBS_IMPORT_LIB)
    add_library(obs_frontend_for_plugin SHARED IMPORTED)
    set_target_properties(obs_frontend_for_plugin PROPERTIES
      IMPORTED_LOCATION "${NTJ_FRONTEND_IMPORT_LIB}"
      IMPORTED_IMPLIB "${NTJ_FRONTEND_IMPORT_LIB}"
      INTERFACE_INCLUDE_DIRECTORIES "${NTJ_FRONTEND_INCLUDE_DIR}")
    target_link_libraries(obs_for_plugin INTERFACE obs_frontend_for_plugin)
  endif()

  add_library(doctor_obs STATIC src/doctor/collect.cpp src/doctor/measure.cpp src/doctor/doctor.cpp)
  target_compile_options(doctor_obs PRIVATE -Wall -Wextra)
  if(NOT WIN32)
    target_compile_options(doctor_obs PRIVATE -fvisibility=hidden)
  endif()
  # The frontend comes with obs_for_plugin: the plugin links OBS's, the tests link a stand-in.
  target_link_libraries(doctor_obs PUBLIC doctor_core obs_for_plugin)
endif()

if(NTJ_BUILD_PLUGIN)
  configure_file(src/version.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/generated/version.hpp @ONLY)

  add_library(ntj-obs-vertical MODULE
    src/plugin-main.cpp
    src/settings.cpp
    src/session.cpp
    src/compose.cpp
    src/doctor_provider.cpp
    src/dock/dock_host.cpp)
  set_target_properties(ntj-obs-vertical PROPERTIES PREFIX "")
  target_include_directories(ntj-obs-vertical PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}/generated)
  target_compile_options(ntj-obs-vertical PRIVATE -Wall -Wextra)
  target_link_libraries(ntj-obs-vertical PRIVATE ntj_vertical_core doctor_obs obs_for_plugin)

  if(WIN32)
    target_link_options(ntj-obs-vertical PRIVATE
      -static -static-libgcc -static-libstdc++
      ${CMAKE_CURRENT_SOURCE_DIR}/src/exports.def)
  else()
    target_compile_options(ntj-obs-vertical PRIVATE -fvisibility=hidden)
    if(APPLE)
      enable_language(OBJCXX)
      target_sources(ntj-obs-vertical PRIVATE src/platform/activity_mac.mm)
      set_source_files_properties(src/platform/activity_mac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
      target_link_libraries(ntj-obs-vertical PRIVATE "-framework Foundation")
    endif()
  endif()

  if(APPLE)
    # A bundle, as OBS wants it: <name>.plugin/Contents/MacOS/<name>, without an ending. OBS's own libraries are found through
    # the OBS app that loads it. packaging/macos/build.sh adds the panel, signs it and makes the package.
    set_target_properties(ntj-obs-vertical PROPERTIES SUFFIX "" BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "")
    set(NTJ_BUNDLE ntj-obs-vertical.plugin/Contents)
    configure_file(packaging/macos/Info.plist.in ${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist @ONLY)
    install(TARGETS ntj-obs-vertical LIBRARY DESTINATION ${NTJ_BUNDLE}/MacOS)
    install(DIRECTORY data/ DESTINATION ${NTJ_BUNDLE}/Resources)
    install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION ${NTJ_BUNDLE}/Resources)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist DESTINATION ${NTJ_BUNDLE})
  else()
    # OBS 33 reads <name>/<name>.dll and <name>/data. It still accepts <name>/bin/64bit, the only layout
    # that older versions know, but calls it a legacy location.
    if(WIN32)
      set(NTJ_BINARY_DIR ntj-obs-vertical)
    else()
      set(NTJ_BINARY_DIR ntj-obs-vertical/bin/64bit)
    endif()
    install(TARGETS ntj-obs-vertical
      LIBRARY DESTINATION ${NTJ_BINARY_DIR}
      RUNTIME DESTINATION ${NTJ_BINARY_DIR})
    install(DIRECTORY data/ DESTINATION ntj-obs-vertical/data)
    install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION ntj-obs-vertical)
  endif()
endif()

if(NTJ_BUILD_HEADLESS_TEST)
  find_library(X11_LIBRARY X11 REQUIRED)

  # The frontend of OBS is not there without its window. This library has the soname of the real one and
  # answers the calls that the plugin makes; the tests load it first.
  add_library(fake_frontend SHARED tests/fake_frontend.cpp tests/doctor_frontend_extra.cpp)
  set_target_properties(fake_frontend PROPERTIES OUTPUT_NAME obs-frontend-api VERSION 0 SOVERSION 0
    BUILD_RPATH "${CMAKE_CURRENT_BINARY_DIR}")
  target_include_directories(fake_frontend PRIVATE tests)
  target_link_libraries(fake_frontend PRIVATE obs_core)

  add_library(obs_bench STATIC tests/obs_bench.cpp)
  target_include_directories(obs_bench PUBLIC tests)
  target_link_libraries(obs_bench PUBLIC obs_core ${X11_LIBRARY} Threads::Threads)

  # the panel DLL without Qt, to try how the plugin loads it, calls it and lets it go
  add_library(stub_panel MODULE src/dock/tests/stub_panel.cpp)
  set_target_properties(stub_panel PROPERTIES PREFIX "")
  target_compile_options(stub_panel PRIVATE -Wall -Wextra -fvisibility=hidden)

  add_executable(headless_test tests/headless_test.cpp)
  target_compile_options(headless_test PRIVATE -Wall -Wextra)
  target_link_libraries(headless_test PRIVATE ntj_vertical_core obs_bench fake_frontend obs_core ${X11_LIBRARY} ${CMAKE_DL_LIBS})

  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/compose_test.cpp)
    add_executable(compose_test tests/compose_test.cpp src/compose.cpp)
    target_include_directories(compose_test PRIVATE src tests)
    target_compile_options(compose_test PRIVATE -Wall -Wextra)
    target_link_libraries(compose_test PRIVATE ntj_vertical_core obs_bench obs_core ${X11_LIBRARY})
  endif()
endif()
