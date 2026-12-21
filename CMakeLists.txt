# Build of the Nestopia core with the Pandory DX front end (ports/pandory). The upstream repository no longer has a
# Linux build; this file is added by the Pandory DX port.
cmake_minimum_required(VERSION 3.10)
project(nestopia_pandory C CXX)

set(NESTOPIA_PANDORY_SDK "" CACHE PATH "Path of a clone of github.com/Poligraf/pandorydx-toolchain")
option(NESTOPIA_STRIP "Strip the device binary" ON)
set(NESTOPIA_SDL2_INCLUDE "" CACHE PATH "Folder with SDL 2.0.7's SDL.h (the headers only; the device's own library is linked)")
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_SKIP_BUILD_RPATH ON)

# The same sources as the upstream Makefile's CXXSRCS (checked against it when this port was made).
file(GLOB CORE_SRC
  ${CMAKE_SOURCE_DIR}/src/*.cpp
  ${CMAKE_SOURCE_DIR}/src/api/*.cpp
  ${CMAKE_SOURCE_DIR}/src/board/*.cpp
  ${CMAKE_SOURCE_DIR}/src/input/*.cpp
  ${CMAKE_SOURCE_DIR}/src/vssystem/*.cpp)

add_library(nstcore STATIC ${CORE_SRC})
target_include_directories(nstcore PUBLIC ${CMAKE_SOURCE_DIR})
# As upstream: C++98, and the core's own zlib use off (this front end reads .zip files itself).
target_compile_definitions(nstcore PUBLIC NST_NO_ZLIB)
set_target_properties(nstcore PROPERTIES CXX_STANDARD 98 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

if(NESTOPIA_PANDORY_SDK)
  set(PLIBS ${NESTOPIA_PANDORY_SDK}/libraries_from_pandoradx)
  if(NOT EXISTS ${PLIBS}/libSDL2-2.0.so.0)
    message(FATAL_ERROR "libSDL2-2.0.so.0 not found in ${PLIBS}")
  endif()
  if(NOT EXISTS ${NESTOPIA_SDL2_INCLUDE}/SDL.h)
    message(FATAL_ERROR "SDL.h not found: git clone --depth 1 --branch release-2.0.7 https://github.com/libsdl-org/SDL and pass -DNESTOPIA_SDL2_INCLUDE=<clone>/include")
  endif()
  add_executable(nestopia ports/pandory/main.cpp)
  target_include_directories(nestopia PRIVATE ${NESTOPIA_SDL2_INCLUDE} ${CMAKE_SOURCE_DIR}/ports/pandory/zlib)
  target_link_libraries(nestopia nstcore ${PLIBS}/libSDL2-2.0.so.0 ${PLIBS}/libz.so.1 m pthread dl)
  target_link_options(nestopia PRIVATE -Wl,-rpath-link,${PLIBS} -Wl,--allow-shlib-undefined)
  if(NESTOPIA_STRIP)
    target_link_options(nestopia PRIVATE -s)
  endif()
  set_target_properties(nestopia PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/pandory/nestopia)
else()
  # A build for the PC (tests and a quick look); needs SDL2 and zlib development files.
  find_package(SDL2 QUIET)
  find_package(ZLIB REQUIRED)
  add_executable(nestopia ports/pandory/main.cpp)
  target_link_libraries(nestopia nstcore ZLIB::ZLIB pthread)
  if(TARGET SDL2::SDL2)
    target_link_libraries(nestopia SDL2::SDL2)
  else()
    target_include_directories(nestopia PRIVATE /usr/include/SDL2)
    target_link_libraries(nestopia SDL2)
  endif()
endif()
