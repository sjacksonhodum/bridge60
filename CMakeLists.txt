cmake_minimum_required(VERSION 3.20)

if(APPLE)
  set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Universal binary")
  set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS")
endif()

if(POLICY CMP0169)
  cmake_policy(SET CMP0169 OLD) # FetchContent_Populate for header-only downloads
endif()

project(bridge60 VERSION 0.2.0 LANGUAGES C)
set(CMAKE_C_STANDARD 11)

option(BRIDGE60_BUILD_OBS_PLUGIN "Build the OBS plugin" ON)
include(FetchContent)

# ---------------------------------------------------------------- libusb
if(APPLE)
  # Built from source so we can ship a universal, self-contained plugin.
  FetchContent_Declare(libusb GIT_REPOSITORY https://github.com/libusb/libusb.git GIT_TAG v1.0.29 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(libusb)
  set(U ${libusb_SOURCE_DIR}/libusb)
  add_library(usb_static STATIC
    ${U}/core.c ${U}/descriptor.c ${U}/hotplug.c ${U}/io.c ${U}/strerror.c ${U}/sync.c
    ${U}/os/events_posix.c ${U}/os/threads_posix.c ${U}/os/darwin_usb.c)
  target_include_directories(usb_static PUBLIC ${U} PRIVATE ${libusb_SOURCE_DIR}/Xcode)
  set_target_properties(usb_static PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
  target_compile_options(usb_static PRIVATE -w)
  target_link_libraries(usb_static PUBLIC "-framework IOKit" "-framework CoreFoundation" "-framework Security" objc)
  set(LIBUSB_TARGET usb_static)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
  set(LIBUSB_TARGET PkgConfig::LIBUSB)
endif()

# ---------------------------------------------------------------- core driver
add_library(hd60s STATIC src/hd60s.c)
target_include_directories(hd60s PUBLIC src)
target_link_libraries(hd60s PUBLIC ${LIBUSB_TARGET})
set_target_properties(hd60s PROPERTIES POSITION_INDEPENDENT_CODE ON)
find_package(Threads REQUIRED)
target_link_libraries(hd60s PUBLIC Threads::Threads)

add_executable(hd60s-test src/hd60s_test.c)
target_link_libraries(hd60s-test PRIVATE hd60s)

# ---------------------------------------------------------------- OBS plugin
if(BRIDGE60_BUILD_OBS_PLUGIN)
  add_library(bridge60 MODULE src/obs/bridge60-obs.c)
  target_link_libraries(bridge60 PRIVATE hd60s m)

  # libobs headers. Symbols are resolved by OBS at load time (no link against libobs), so one
  # binary works with any recent OBS: the universal macOS bundle runs in both Apple Silicon and
  # Intel OBS, and on Linux no libobs development package is needed. System headers are used
  # when present (Linux distro packages ship them); otherwise they are downloaded.
  set(OBS_VERSION "31.0.0" CACHE STRING "OBS headers to download if none are installed")
  if(NOT APPLE)
    find_path(OBS_SYSTEM_INCLUDE obs-module.h PATH_SUFFIXES obs)
  endif()
  if(OBS_SYSTEM_INCLUDE AND EXISTS ${OBS_SYSTEM_INCLUDE}/obsconfig.h)
    message(STATUS "bridge60: using installed libobs headers in ${OBS_SYSTEM_INCLUDE}")
    target_include_directories(bridge60 PRIVATE ${OBS_SYSTEM_INCLUDE})
    # OBS 32+ headers include <simde/...> from a system package that distros often treat as
    # build-only. It's header-only, so fetch it if missing.
    find_path(SIMDE_INCLUDE simde/x86/sse2.h)
    if(NOT SIMDE_INCLUDE)
      FetchContent_Declare(simde URL https://github.com/simd-everywhere/simde/archive/refs/tags/v0.8.2.tar.gz DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
      FetchContent_GetProperties(simde)
      if(NOT simde_POPULATED)
        FetchContent_Populate(simde)
      endif()
      target_include_directories(bridge60 PRIVATE ${simde_SOURCE_DIR})
    endif()
  else()
    FetchContent_Declare(obs URL https://github.com/obsproject/obs-studio/archive/refs/tags/${OBS_VERSION}.tar.gz DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(obs)
    if(NOT obs_POPULATED)
      FetchContent_Populate(obs)
    endif()
    configure_file(cmake/obsconfig.h.in ${CMAKE_BINARY_DIR}/obs-include/obsconfig.h COPYONLY)
    target_include_directories(bridge60 PRIVATE ${obs_SOURCE_DIR}/libobs ${CMAKE_BINARY_DIR}/obs-include)
  endif()

  if(APPLE)
    target_link_options(bridge60 PRIVATE -undefined dynamic_lookup)
    set_target_properties(bridge60 PROPERTIES
      BUNDLE TRUE
      BUNDLE_EXTENSION plugin
      MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/cmake/Plugin-Info.plist.in
      MACOSX_BUNDLE_GUI_IDENTIFIER com.bridge60.obs-plugin
      MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
      MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
      PREFIX "")
    add_custom_command(TARGET bridge60 POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_CONTENT_DIR:bridge60>/Resources/locale
      COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/data/locale/en-US.ini $<TARGET_BUNDLE_CONTENT_DIR:bridge60>/Resources/locale/
      COMMAND codesign --force --sign - $<TARGET_BUNDLE_DIR:bridge60>)
  else()
    # bridge60.so with only libobs left undefined; keep everything else local to the module.
    set_target_properties(bridge60 PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
    # Staged in OBS's per-user plugin layout: <plugins>/bridge60/bin/64bit/bridge60.so + data/.
    set(STAGE ${CMAKE_BINARY_DIR}/obs-plugin/bridge60)
    set_target_properties(bridge60 PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${STAGE}/bin/64bit)
    add_custom_command(TARGET bridge60 POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/data ${STAGE}/data)
    file(WRITE ${STAGE}/VERSION "${PROJECT_VERSION}\n") # read by the tray app

    # System-wide install for distro packagers (the install script does a per-user install).
    include(GNUInstallDirs)
    set(BRIDGE60_OBS_PLUGIN_DIR "${CMAKE_INSTALL_LIBDIR}/obs-plugins" CACHE STRING "Where OBS looks for system plugins")
    set(BRIDGE60_OBS_DATA_DIR "${CMAKE_INSTALL_DATAROOTDIR}/obs/obs-plugins/bridge60" CACHE STRING "Plugin data dir")
    install(TARGETS bridge60 LIBRARY DESTINATION ${BRIDGE60_OBS_PLUGIN_DIR})
    install(DIRECTORY data/ DESTINATION ${BRIDGE60_OBS_DATA_DIR})
    install(TARGETS hd60s-test RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(PROGRAMS linux/bridge60-tray.py DESTINATION ${CMAKE_INSTALL_BINDIR} RENAME bridge60)
    install(FILES linux/60-bridge60.rules DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/udev/rules.d)
    install(FILES linux/com.bridge60.tray.desktop DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)
    install(FILES linux/icons/bridge60.png DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/256x256/apps)
    install(FILES linux/icons/bridge60.svg DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps)
    install(DIRECTORY linux/icons/ DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/bridge60/icons)
  endif()
endif()
