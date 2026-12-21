# The translation engine (analysis/translation-engine.md). Here: the decoder, a library that needs nothing.
#   cmake -G Ninja -S src/p18-engine -B <dir> [-DP18_TESTS=ON]; cmake --build <dir> -j ${P18_JOBS:-4}
# Languages: Homebrew's LLVM 23.1.7 CMake files, which P18_TESTS reads, need both C and CXX.
cmake_minimum_required(VERSION 3.24)
project(p18-engine LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(p18_decode STATIC decode/decode.cpp decode/names.cpp)
target_include_directories(p18_decode PUBLIC decode)
target_compile_options(p18_decode PRIVATE -Wall -Wextra -ffreestanding -fno-exceptions -fno-rtti)

option(P18_TESTS "the programs of tests/p18/decoder.sh" OFF)
if(P18_TESTS)
  # LLVM's directory: -DCMAKE_PREFIX_PATH=<Homebrew>/opt/llvm
  find_package(LLVM CONFIG REQUIRED)
  set(P18_TEST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/p18/decoder CACHE PATH "where check.cpp is")
  set(tests ${P18_TEST_SOURCES})
  add_executable(check ${tests}/check.cpp)
  target_include_directories(check SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
  target_compile_options(check PRIVATE -Wall -Wextra)
  target_link_libraries(check PRIVATE p18_decode LLVM)
  add_executable(records ${tests}/records.cpp)
  target_compile_options(records PRIVATE -Wall -Wextra)
  target_link_libraries(records PRIVATE p18_decode)
endif()
