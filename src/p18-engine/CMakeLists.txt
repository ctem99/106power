# The translation engine: the decoder, a library that needs nothing, and with P18_TRANSLATOR the translator, which needs LLVM.
#   cmake -G Ninja -S src/p18-engine -B <dir> [-DP18_TRANSLATOR=ON [-DP18_BENCH=<directory of the bench's state.h>]]
#   cmake --build <dir> -j ${P18_JOBS:-4}
# LLVM's directory: -DCMAKE_PREFIX_PATH=<Homebrew>/opt/llvm
# Languages: Homebrew's LLVM 23.1.7 CMake files need both C and CXX.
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

option(P18_TRANSLATOR "the translator from x86 code to POWER8 objects" OFF)
if(P18_TRANSLATOR)
  find_package(LLVM CONFIG REQUIRED)
  file(GLOB lifts CONFIGURE_DEPENDS lift/*.cpp)
  add_library(p18_translate STATIC ${lifts} object.cpp)
  target_include_directories(p18_translate PUBLIC . lift)
  target_include_directories(p18_translate SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
  target_compile_options(p18_translate PRIVATE -Wall -Wextra)
  if(NOT LLVM_ENABLE_RTTI)
    target_compile_options(p18_translate PUBLIC -fno-rtti)
  endif()
  target_link_libraries(p18_translate PUBLIC p18_decode LLVM)

  # C++ for the POWER8 side as bitcode, one file for each byte order of the host: <name>-big.bc, <name>-little.bc
  function(p18_bitcode name flags)
    foreach(order big little)
      set(triple powerpc64-linux-gnu)
      if(order STREQUAL little)
        set(triple powerpc64le-linux-gnu)
      endif()
      set(parts)
      foreach(source ${ARGN})
        get_filename_component(base ${source} NAME_WE)
        set(part ${CMAKE_CURRENT_BINARY_DIR}/${name}-${order}.${base}.bc)
        add_custom_command(OUTPUT ${part} VERBATIM DEPFILE ${part}.d DEPENDS ${source}
          COMMAND ${LLVM_TOOLS_BINARY_DIR}/clang++ --target=${triple} -mcpu=pwr8 -std=c++20 -O2 -Wall -Wextra -ffreestanding
                  -fno-exceptions -fno-rtti -fno-ident -fno-asynchronous-unwind-tables -I ${CMAKE_CURRENT_SOURCE_DIR}
                  -I ${CMAKE_CURRENT_SOURCE_DIR}/decode ${flags} -MD -MF ${part}.d -MT ${part} -emit-llvm -c ${source} -o ${part})
        list(APPEND parts ${part})
      endforeach()
      set(whole ${CMAKE_CURRENT_BINARY_DIR}/${name}-${order}.bc)
      add_custom_command(OUTPUT ${whole} VERBATIM DEPENDS ${parts} COMMAND ${LLVM_TOOLS_BINARY_DIR}/llvm-link ${parts} -o ${whole})
      add_custom_target(${name}-${order} ALL DEPENDS ${whole})
    endforeach()
  endfunction()
  file(GLOB routines CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/routines/*.cpp)
  p18_bitcode(routines "" ${routines})

  # The runtime as an object for each byte order, with what it uses of the routines: runtime-big.o, runtime-little.o
  file(GLOB runtimes CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/*.cpp)
  p18_bitcode(runtime "" ${runtimes})
  foreach(order big little)
    set(triple powerpc64-linux-gnu)
    if(order STREQUAL little)
      set(triple powerpc64le-linux-gnu)
    endif()
    set(part ${CMAKE_CURRENT_BINARY_DIR}/runtime-${order})
    add_custom_command(OUTPUT ${part}.o VERBATIM DEPENDS ${part}.bc ${CMAKE_CURRENT_BINARY_DIR}/routines-${order}.bc
      COMMAND ${LLVM_TOOLS_BINARY_DIR}/llvm-link -only-needed ${part}.bc ${CMAKE_CURRENT_BINARY_DIR}/routines-${order}.bc -o ${part}.whole.bc
      COMMAND ${LLVM_TOOLS_BINARY_DIR}/clang++ --target=${triple} -mcpu=pwr8 -O2 -Wall -Wextra -c ${part}.whole.bc -o ${part}.o)
    add_custom_target(runtime-object-${order} ALL DEPENDS ${part}.o)
    add_dependencies(runtime-object-${order} runtime-${order} routines-${order})
  endforeach()

  add_executable(p18-program elf/main.cpp elf/elf.cpp elf/translate.cpp)
  target_compile_options(p18-program PRIVATE -Wall -Wextra)
  target_link_libraries(p18-program PRIVATE p18_translate)
  target_compile_definitions(p18-program PRIVATE P18_ROUTINES_BIG="${CMAKE_CURRENT_BINARY_DIR}/routines-big.bc"
    P18_ROUTINES_LITTLE="${CMAKE_CURRENT_BINARY_DIR}/routines-little.bc")
  add_dependencies(p18-program routines-big routines-little)

  set(P18_BENCH "" CACHE PATH "where the state.h of tools/p18-engine/bench is; its adapter p18-bench is built when given")
  if(P18_BENCH)
    p18_bitcode(bench "-DP18_BENCH_STATE=\"${P18_BENCH}/state.h\"" ${CMAKE_CURRENT_SOURCE_DIR}/bench/runtime.cpp)
    set(P18_PROBE "" CACHE FILEPATH "a source with instructions a test of the frame does by itself; p18-probe is the adapter with it")
    add_executable(p18-bench bench/adapter.cpp)
    set(adapters p18-bench)
    if(P18_PROBE)
      add_executable(p18-probe bench/adapter.cpp ${P18_PROBE})
      target_compile_definitions(p18-probe PRIVATE P18_PROBE)
      list(APPEND adapters p18-probe)
    endif()
    foreach(adapter ${adapters})
      target_compile_options(${adapter} PRIVATE -Wall -Wextra)
      target_link_libraries(${adapter} PRIVATE p18_translate)
      add_dependencies(${adapter} routines-big routines-little bench-big bench-little)
      foreach(name ROUTINES BENCH)
        foreach(order BIG LITTLE)
          string(TOLOWER ${name}-${order} file)
          target_compile_definitions(${adapter} PRIVATE P18_${name}_${order}="${CMAKE_CURRENT_BINARY_DIR}/${file}.bc")
        endforeach()
      endforeach()
    endforeach()
  endif()
endif()
