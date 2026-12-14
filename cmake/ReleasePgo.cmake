# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

set(ABCD_PGO OFF CACHE STRING "Release profiling phase (OFF, GENERATE, USE)")
set_property(CACHE ABCD_PGO PROPERTY STRINGS OFF GENERATE USE)
if(ABCD_PGO STREQUAL "OFF")
  return()
endif()
if(NOT ABCD_PGO MATCHES "^(GENERATE|USE)$" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release"
   OR CMAKE_CONFIGURATION_TYPES OR BUILD_SHARED_LIBS)
  message(FATAL_ERROR "PGO requires GENERATE or USE in a single-config static Release build")
endif()

# Only the CLI is trained. Test executables may link the optimized archives
# but must never consume the CLI's linker profile as their own.
set(pgo_targets abcd_abc abcd_file abcd_analysis abcd_source abcd_structure
                abcd_corpus abcd_process abc_structure)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  foreach(t IN LISTS pgo_targets)
    set_property(TARGET ${t} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
  endforeach()
  if(ABCD_PGO STREQUAL "GENERATE")
    target_link_options(abc_structure PRIVATE /GENPROFILE:EXACT)
  else()
    if(NOT EXISTS "${CMAKE_BINARY_DIR}/abcd.pgd")
      message(FATAL_ERROR "Missing abcd.pgd from the instrumented link")
    endif()
    target_link_options(abc_structure PRIVATE /USEPROFILE)
  endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$")
  if(ABCD_PGO STREQUAL "GENERATE")
    foreach(t IN LISTS pgo_targets)
      target_compile_options(${t} PRIVATE -fprofile-generate -fprofile-update=atomic)
    endforeach()
    target_link_options(abc_structure PRIVATE -fprofile-generate)
  else()
    set(profile "${CMAKE_BINARY_DIR}/abcd.profdata")
    if(NOT EXISTS "${profile}")
      message(FATAL_ERROR "Missing merged CLI profile")
    endif()
    file(SHA256 "${profile}" profile_digest)
    foreach(t IN LISTS pgo_targets)
      # A replacement at the same path must invalidate Ninja's compile commands.
      # External caches may discard unused defines during preprocessing.
      target_compile_definitions(${t} PRIVATE ABCD_PGO_DIGEST_${profile_digest})
      set_property(TARGET ${t} PROPERTY CXX_COMPILER_LAUNCHER "")
      target_compile_options(${t} PRIVATE "-fprofile-use=${profile}" -Werror=profile-instr-out-of-date)
    endforeach()
  endif()
else()
  message(FATAL_ERROR "Unsupported PGO compiler")
endif()
