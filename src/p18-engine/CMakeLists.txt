# The translation engine: the decoder, a library that needs nothing, and with P18_TRANSLATOR the translator, which needs LLVM.
#   cmake -G Ninja -S src/p18-engine -B <dir> [-DP18_TRANSLATOR=ON [-DP18_BENCH=<directory of the bench's state.h>]]
#   cmake --build <dir> -j ${P18_JOBS:-4}
# The translator links a kept file (cache/) with -DP18_LINKER=<GNU ld with elf64ppc and elf64lppc>, with which p18-run is linked too.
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

add_library(p18_decode STATIC decode/decode.cpp decode/names.cpp arm64/decode.cpp arm64/names.cpp)
target_include_directories(p18_decode PUBLIC decode)
target_compile_options(p18_decode PRIVATE -Wall -Wextra -ffreestanding -fno-exceptions -fno-rtti)

option(P18_TRANSLATOR "the translator from x86 code to POWER8 objects" OFF)
if(P18_TRANSLATOR)
  find_package(LLVM CONFIG REQUIRED)
  file(GLOB lifts CONFIGURE_DEPENDS lift/*.cpp)
  foreach(source frame run integer branches loads atomics system structures vectors floats)
    list(APPEND lifts arm64/${source}.cpp)
  endforeach()
  add_library(p18_translate STATIC ${lifts} object.cpp)
  target_include_directories(p18_translate PUBLIC . lift)
  target_include_directories(p18_translate SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
  target_compile_options(p18_translate PRIVATE -Wall -Wextra)
  if(NOT LLVM_ENABLE_RTTI)
    target_compile_options(p18_translate PUBLIC -fno-rtti)
  endif()
  if(TARGET LLVM)                                     # LLVM as one shared library, or as static ones
    set(llvm LLVM)
  else()
    llvm_map_components_to_libnames(llvm PowerPC Passes Linker IRReader)
  endif()
  target_link_libraries(p18_translate PUBLIC p18_decode ${llvm})

  # The engine's version, by which it knows the kept files it made: the sum of its sources and of LLVM's version
  file(GLOB versioned RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS CMakeLists.txt *.h *.cpp decode/*.* lift/*.* routines/*.*
    runtime/*.* elf/*.* cache/*.* jit/*.*)
  set(version "LLVM ${LLVM_PACKAGE_VERSION}\n")
  foreach(source ${versioned})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source})
    file(SHA256 ${CMAKE_CURRENT_SOURCE_DIR}/${source} sum)
    string(APPEND version "${source} ${sum}\n")
  endforeach()
  string(SHA256 version "${version}")
  string(REGEX REPLACE "(..)" "0x\\1," version ${version})
  file(CONFIGURE OUTPUT version/p18-version.h CONTENT "#pragma once
namespace p18 {
constexpr unsigned char engine_version[32] = {@version@};
}
" @ONLY)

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
                  -I ${CMAKE_CURRENT_SOURCE_DIR}/decode -I ${CMAKE_CURRENT_BINARY_DIR}/version ${flags} -MD -MF ${part}.d -MT ${part} -emit-llvm -c ${source} -o ${part})
        list(APPEND parts ${part})
      endforeach()
      set(whole ${CMAKE_CURRENT_BINARY_DIR}/${name}-${order}.bc)
      add_custom_command(OUTPUT ${whole} VERBATIM DEPENDS ${parts} COMMAND ${LLVM_TOOLS_BINARY_DIR}/llvm-link ${parts} -o ${whole})
      add_custom_target(${name}-${order} ALL DEPENDS ${whole})
    endforeach()
  endfunction()
  file(GLOB routines CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/routines/*.cpp)
  p18_bitcode(routines "" ${routines})
  p18_bitcode(arm64-routines "" ${CMAKE_CURRENT_SOURCE_DIR}/arm64/routines.cpp ${CMAKE_CURRENT_SOURCE_DIR}/arm64/exact.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/routines/locked.cpp)

  # The runtime, with the JIT, as an object for each byte order, with what it uses of the routines: runtime-big.o,
  # runtime-little.o. Linked without a program it is p18-run-big and p18-run-little (cache/open.cpp).
  file(GLOB runtimes CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/jit/*.cpp)
  list(APPEND runtimes ${CMAKE_CURRENT_SOURCE_DIR}/decode/decode.cpp)
  p18_bitcode(runtime "" ${runtimes} ${CMAKE_CURRENT_SOURCE_DIR}/cache/open.cpp ${CMAKE_CURRENT_SOURCE_DIR}/cache/sha256.cpp)
  # The one for arm64 programs: arm64-runtime-big.o, arm64-runtime-little.o
  p18_bitcode(arm64-runtime "" ${CMAKE_CURRENT_SOURCE_DIR}/arm64/program.cpp ${CMAKE_CURRENT_SOURCE_DIR}/runtime/image.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/linux.cpp ${CMAKE_CURRENT_SOURCE_DIR}/runtime/message.cpp)
  find_program(P18_LINKER NAMES powerpc64-linux-gnu-ld powerpc64le-linux-gnu-ld DOC "GNU ld with elf64ppc and elf64lppc")
  file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/program.h base REGEX "engine_base = 0x")
  string(REGEX REPLACE ".*engine_base = (0x[0-9A-Fa-f]+).*" "\\1" base "${base}")
  foreach(order big little)
    set(triple powerpc64-linux-gnu)
    set(emulation elf64ppc)
    if(order STREQUAL little)
      set(triple powerpc64le-linux-gnu)
      set(emulation elf64lppc)
    endif()
    foreach(prefix arm64- "")                         # the last one, x86-64's, stays in `part` for p18-run
      set(part ${CMAKE_CURRENT_BINARY_DIR}/${prefix}runtime-${order})
      set(own ${CMAKE_CURRENT_BINARY_DIR}/${prefix}routines-${order}.bc)
      add_custom_command(OUTPUT ${part}.o VERBATIM DEPENDS ${part}.bc ${own}
        COMMAND ${LLVM_TOOLS_BINARY_DIR}/llvm-link -only-needed ${part}.bc ${own} -o ${part}.whole.bc
        COMMAND ${LLVM_TOOLS_BINARY_DIR}/clang++ --target=${triple} -mcpu=pwr8 -O2 -Wall -Wextra -c ${part}.whole.bc -o ${part}.o)
      add_custom_target(${prefix}runtime-object-${order} ALL DEPENDS ${part}.o)
      add_dependencies(${prefix}runtime-object-${order} ${prefix}runtime-${order} ${prefix}routines-${order})
    endforeach()
    if(P18_LINKER)
      set(run ${CMAKE_CURRENT_BINARY_DIR}/p18-run-${order})
      add_custom_command(OUTPUT ${run} VERBATIM DEPENDS ${part}.o
        COMMAND ${P18_LINKER} -m ${emulation} -static -Ttext-segment=${base} -z noexecstack -o ${run} ${part}.o)
      add_custom_target(p18-run-file-${order} ALL DEPENDS ${run})
      add_dependencies(p18-run-file-${order} runtime-object-${order})
    endif()
  endforeach()

  add_executable(p18-program elf/main.cpp elf/elf.cpp elf/translate.cpp cache/folder.cpp cache/machine.cpp cache/parts.cpp
    cache/write.cpp)
  target_include_directories(p18-program PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/version)
  target_compile_options(p18-program PRIVATE -Wall -Wextra)
  target_link_libraries(p18-program PRIVATE p18_translate)
  target_compile_definitions(p18-program PRIVATE P18_LINKER="${P18_LINKER}" P18_ROUTINES_BIG="${CMAKE_CURRENT_BINARY_DIR}/routines-big.bc"
    P18_ROUTINES_LITTLE="${CMAKE_CURRENT_BINARY_DIR}/routines-little.bc" P18_ARM64_ROUTINES_BIG="${CMAKE_CURRENT_BINARY_DIR}/arm64-routines-big.bc"
    P18_ARM64_ROUTINES_LITTLE="${CMAKE_CURRENT_BINARY_DIR}/arm64-routines-little.bc")
  add_dependencies(p18-program routines-big routines-little arm64-routines-big arm64-routines-little)

  set(P18_BENCH "" CACHE PATH "where the state.h of tools/p18-engine/bench is; its adapter p18-bench is built when given")
  if(P18_BENCH)
    p18_bitcode(bench "-DP18_BENCH_STATE=\"${P18_BENCH}/state.h\"" ${CMAKE_CURRENT_SOURCE_DIR}/bench/runtime.cpp)
    set(P18_PROBE "" CACHE FILEPATH "a source with instructions a test of the frame does by itself; p18-probe is the adapter with it")
    file(GLOB jits CONFIGURE_DEPENDS jit/*.cpp)          # the JIT, for the program and, but for its routines, for its listing
    p18_bitcode(jit "-DP18_BENCH_STATE=\"${P18_BENCH}/state.h\";-DP18_BENCH_JIT" ${CMAKE_CURRENT_SOURCE_DIR}/bench/runtime.cpp ${jits}
      ${CMAKE_CURRENT_SOURCE_DIR}/decode/decode.cpp)
    list(FILTER jits EXCLUDE REGEX "/(host|whole[a-z0-9_]*)\\.cpp$")
    add_library(p18_jit STATIC bench/listing.cpp ${jits})
    target_compile_options(p18_jit PRIVATE -Wall -Wextra)
    target_link_libraries(p18_jit PUBLIC p18_translate)
    add_executable(p18-bench bench/adapter.cpp)
    set(adapters p18-bench)

    # The bench of arm64 code: tools/p18-engine/arm64 beside the other
    set(header ${P18_BENCH}/../arm64/bench.h)
    p18_bitcode(arm64-bench "-DP18_ARM64_BENCH_H=\"${header}\"" ${CMAKE_CURRENT_SOURCE_DIR}/bench/arm64_runtime.cpp)
    add_executable(p18-arm64-bench bench/arm64.cpp)
    target_compile_options(p18-arm64-bench PRIVATE -Wall -Wextra)
    target_link_libraries(p18-arm64-bench PRIVATE p18_translate)
    add_dependencies(p18-arm64-bench arm64-routines-big arm64-routines-little arm64-bench-big arm64-bench-little)
    target_compile_definitions(p18-arm64-bench PRIVATE P18_ARM64_BENCH_H="${header}"
      P18_ARM64_ROUTINES_BIG="${CMAKE_CURRENT_BINARY_DIR}/arm64-routines-big.bc" P18_ARM64_ROUTINES_LITTLE="${CMAKE_CURRENT_BINARY_DIR}/arm64-routines-little.bc"
      P18_ARM64_BENCH_BIG="${CMAKE_CURRENT_BINARY_DIR}/arm64-bench-big.bc" P18_ARM64_BENCH_LITTLE="${CMAKE_CURRENT_BINARY_DIR}/arm64-bench-little.bc")
    add_executable(p18-arm64-cases ${P18_BENCH}/../arm64/cases.cpp)
    target_compile_options(p18-arm64-cases PRIVATE -Wall -Wextra)
    target_include_directories(p18-arm64-cases PRIVATE ${P18_BENCH}/../arm64 arm64)
    target_link_libraries(p18-arm64-cases PRIVATE p18_decode)
    if(P18_PROBE)
      add_executable(p18-probe bench/adapter.cpp ${P18_PROBE})
      target_compile_definitions(p18-probe PRIVATE P18_PROBE)
      list(APPEND adapters p18-probe)
    endif()
    foreach(adapter ${adapters})
      target_compile_options(${adapter} PRIVATE -Wall -Wextra)
      target_link_libraries(${adapter} PRIVATE p18_jit)
      add_dependencies(${adapter} routines-big routines-little bench-big bench-little jit-big jit-little)
      foreach(name ROUTINES BENCH JIT)
        foreach(order BIG LITTLE)
          string(TOLOWER ${name}-${order} file)
          target_compile_definitions(${adapter} PRIVATE P18_${name}_${order}="${CMAKE_CURRENT_BINARY_DIR}/${file}.bc")
        endforeach()
      endforeach()
    endforeach()
  endif()
endif()
