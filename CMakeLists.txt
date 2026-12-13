cmake_minimum_required(VERSION 3.16)
project(lighthaar VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LH_BUILD_TESTS "Build the unit tests" ON)
option(LH_BUILD_TOOLS "Build the lighthaar command line tool" ON)
option(LH_BUILD_GSTREAMER "Build the GStreamer plugin" ON)
option(LH_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(MSVC)
  add_compile_options(/W4)
else()
  add_compile_options(-Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion)
  if(LH_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

add_library(lighthaar
  lib/src/codec.cpp
  lib/src/coefcoder.cpp
  lib/src/wavelet.cpp
)
target_include_directories(lighthaar
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/include> $<INSTALL_INTERFACE:include>
  PRIVATE lib/src
)
set_target_properties(lighthaar PROPERTIES POSITION_INDEPENDENT_CODE ON)

include(GNUInstallDirs)
install(TARGETS lighthaar ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY lib/include/lighthaar DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

set(LH_TOOL_SOURCES tools/y4m.cpp tools/ivf.cpp)

if(LH_BUILD_TOOLS)
  # The CMake target is named differently from the library, the binary is not.
  add_executable(lighthaar-tool tools/main.cpp ${LH_TOOL_SOURCES})
  target_link_libraries(lighthaar-tool PRIVATE lighthaar)
  target_include_directories(lighthaar-tool PRIVATE tools)
  set_target_properties(lighthaar-tool PROPERTIES OUTPUT_NAME lighthaar)
  install(TARGETS lighthaar-tool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# GStreamer plugin: a module loaded by GStreamer from its plugin directory.
if(LH_BUILD_GSTREAMER)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(GST QUIET IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
  endif()
  if(TARGET PkgConfig::GST)
    add_library(gstlighthaar MODULE gst/gstlighthaar.c gst/gstlighthaarenc.c gst/gstlighthaardec.c)
    target_link_libraries(gstlighthaar PRIVATE lighthaar PkgConfig::GST)
    set_target_properties(gstlighthaar PROPERTIES
      C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    install(TARGETS gstlighthaar LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/gstreamer-1.0)
  else()
    message(STATUS "GStreamer 1.0 development files not found: the GStreamer plugin is not built")
  endif()
endif()

if(LH_BUILD_TESTS)
  enable_testing()
  foreach(name test_wavelet test_rangecoder test_codec test_y4m test_ivf)
    add_executable(${name} tests/${name}.cpp)
    target_link_libraries(${name} PRIVATE lighthaar)
    target_include_directories(${name} PRIVATE lib/src tests tools)
    add_test(NAME ${name} COMMAND ${name})
  endforeach()
  foreach(name test_y4m test_ivf)
    target_sources(${name} PRIVATE ${LH_TOOL_SOURCES})
  endforeach()
  # Runs the lighthaar binary: it needs its path and a writable directory.
  if(LH_BUILD_TOOLS)
    add_executable(test_tool tests/test_tool.cpp ${LH_TOOL_SOURCES})
    target_link_libraries(test_tool PRIVATE lighthaar)
    target_include_directories(test_tool PRIVATE lib/include tests tools)
    target_compile_definitions(test_tool PRIVATE LIGHTHAAR_BIN="$<TARGET_FILE:lighthaar-tool>")
    add_dependencies(test_tool lighthaar-tool)
    add_test(NAME test_tool COMMAND test_tool ${CMAKE_CURRENT_BINARY_DIR})
  endif()
  # The GStreamer test loads the plugin built above, not the installed one:
  # it needs its directory and a registry of its own.
  if(TARGET gstlighthaar AND LH_BUILD_GSTREAMER)
    pkg_check_modules(GST_CHECK QUIET IMPORTED_TARGET gstreamer-check-1.0)
    if(TARGET PkgConfig::GST_CHECK)
      # Only our plugin is loaded: an empty system plugin directory keeps the
      # test independent of the installed plugins (some of which leak when
      # scanned under ASan).
      file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/gst-no-system-plugins)
      foreach(t test_gst_enc test_gst_dec)
        add_executable(${t} tests/gst/${t}.c)
        target_link_libraries(${t} PRIVATE lighthaar PkgConfig::GST PkgConfig::GST_CHECK m)
        target_include_directories(${t} PRIVATE lib/include)
        set_target_properties(${t} PROPERTIES
          C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
        add_dependencies(${t} gstlighthaar)
        add_test(NAME ${t} COMMAND ${t})
        # GST_REGISTRY_FORK=no: scan plugins in the test process itself; the
        # separate gst-plugin-scanner cannot load a plugin built with ASan.
        set_tests_properties(${t} PROPERTIES ENVIRONMENT
          "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/gst/lsan.supp;GST_REGISTRY_FORK=no;GST_PLUGIN_PATH=${CMAKE_CURRENT_BINARY_DIR};GST_REGISTRY=${CMAKE_CURRENT_BINARY_DIR}/gst-registry-${t}.bin;GST_PLUGIN_SYSTEM_PATH_1_0=${CMAKE_CURRENT_BINARY_DIR}/gst-no-system-plugins")
      endforeach()
    else()
      message(STATUS "GStreamer check library not found: the GStreamer plugin test is not built")
    endif()
  endif()
endif()
