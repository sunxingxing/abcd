# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

if(BUILD_SHARED_LIBS)
  message(FATAL_ERROR "The CLI allocator requires a static abcd build")
endif()

include(FetchContent)
# Consume only the upstream amalgamation, without its install rules or
# process-wide malloc redirection. Compile as C++ for throwing operator new.
FetchContent_Declare(abcd_mimalloc
  URL https://codeload.github.com/microsoft/mimalloc/tar.gz/refs/tags/v3.7.2
  URL_HASH SHA256=17dc88504eeb6afd06608fb3ee9ded73e1b482a8a606fbccf195a0fd3200b7eb
  SOURCE_SUBDIR abcd-no-subproject)
FetchContent_MakeAvailable(abcd_mimalloc)
set(mi_source "${abcd_mimalloc_SOURCE_DIR}/src/static.c")
set_source_files_properties("${mi_source}" PROPERTIES LANGUAGE CXX)
add_library(abcd_windows_heap STATIC "${mi_source}")
target_compile_features(abcd_windows_heap PRIVATE cxx_std_17)
# Build the same amalgamation in both PGO phases. The upstream CMake
# subproject is intentionally skipped, so configure its compile switches here.
target_compile_definitions(abcd_windows_heap PRIVATE MI_STATIC_LIB
  "$<$<CONFIG:Release>:MI_STATS=0;MI_PROFILE=0>")
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  # mimalloc-new-delete.h guards aligned overloads with __cplusplus.
  # mi_new has C linkage but throws std::bad_alloc. Undo /EHsc's
  # extern-C no-throw assumption only at this boundary.
  set_property(SOURCE tools/windows_allocator.cc APPEND PROPERTY COMPILE_OPTIONS /Zc:__cplusplus /EHc-)
  target_compile_options(abcd_windows_heap PRIVATE /EHc-)
  # Release already uses /O2. Keep the portable binary usable on pre-AVX2 CPUs.
  option(ABCD_MIMALLOC_AVX2 "Require an AVX2-capable Windows x64 CPU for the Release heap" OFF)
  if(ABCD_MIMALLOC_AVX2)
    if(NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
      message(FATAL_ERROR "ABCD_MIMALLOC_AVX2 requires the MSVC x64 target")
    endif()
    target_compile_options(abcd_windows_heap PRIVATE "$<$<CONFIG:Release>:/arch:AVX2>")
  endif()
  # ReleasePgo.cmake configures the CLI before this target exists.
  if(ABCD_PGO MATCHES "^(GENERATE|USE)$")
    set_property(TARGET abcd_windows_heap PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
  endif()
endif()
target_include_directories(abcd_windows_heap SYSTEM PUBLIC "${abcd_mimalloc_SOURCE_DIR}/include")
target_link_libraries(abcd_windows_heap PRIVATE psapi shell32 user32 advapi32 bcrypt)
target_sources(abc_structure PRIVATE tools/windows_allocator.cc)
target_link_libraries(abc_structure PRIVATE abcd_windows_heap)
target_link_options(abc_structure PRIVATE /LARGEADDRESSAWARE)
if(BUILD_TESTING)
  add_executable(windows_allocator_test tests/unit/tools/windows_allocator_test.cc tools/windows_allocator.cc)
  target_compile_features(windows_allocator_test PRIVATE cxx_std_20)
  target_link_libraries(windows_allocator_test PRIVATE abcd_windows_heap)
  add_test(NAME windows_allocator_test COMMAND windows_allocator_test)
endif()
install(FILES "${abcd_mimalloc_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME mimalloc-MIT.txt)
