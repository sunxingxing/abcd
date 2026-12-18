# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

if(BUILD_SHARED_LIBS)
  message(FATAL_ERROR "The CLI allocator requires a static abcd build")
endif()

include(FetchContent)
# Consume only the upstream amalgamation, without its install rules or
# process-wide malloc redirection. Compile as C++ for throwing operator new.
FetchContent_Declare(abcd_mimalloc
  URL https://codeload.github.com/microsoft/mimalloc/tar.gz/refs/tags/v2.2.3
  URL_HASH SHA256=ac5ba94172b60823215a22b87ae923c5b05ef0cdd9047df2a832c16da02a6447
  SOURCE_SUBDIR abcd-no-subproject)
FetchContent_MakeAvailable(abcd_mimalloc)
set(mi_source "${abcd_mimalloc_SOURCE_DIR}/src/static.c")
set_source_files_properties("${mi_source}" PROPERTIES LANGUAGE CXX)
add_library(abcd_windows_heap STATIC "${mi_source}")
target_compile_features(abcd_windows_heap PRIVATE cxx_std_17)
target_compile_definitions(abcd_windows_heap PRIVATE MI_STATIC_LIB)
target_include_directories(abcd_windows_heap SYSTEM PUBLIC "${abcd_mimalloc_SOURCE_DIR}/include")
target_link_libraries(abcd_windows_heap PRIVATE psapi shell32 user32 advapi32 bcrypt)
target_sources(abc_structure PRIVATE tools/windows_allocator.cc)
target_link_libraries(abc_structure PRIVATE abcd_windows_heap)
target_link_options(abc_structure PRIVATE /LARGEADDRESSAWARE)
install(FILES "${abcd_mimalloc_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME mimalloc-MIT.txt)
