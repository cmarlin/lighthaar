cmake_minimum_required(VERSION 3.16)
project(lighthaar VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LH_BUILD_TESTS "Build the unit tests" ON)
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

if(LH_BUILD_TESTS)
  enable_testing()
  foreach(name test_wavelet test_rangecoder test_codec)
    add_executable(${name} tests/${name}.cpp)
    target_link_libraries(${name} PRIVATE lighthaar)
    target_include_directories(${name} PRIVATE lib/src tests)
    add_test(NAME ${name} COMMAND ${name})
  endforeach()
endif()
