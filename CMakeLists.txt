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
endif()
