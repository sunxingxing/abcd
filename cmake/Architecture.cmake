# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
# Inspect configured targets, including private links, after all declarations.
function(abcd_check_links target)
  foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
    get_target_property(links ${target} ${property})
    if(links)
      string(REGEX MATCHALL "abcd_[A-Za-z0-9_]+" dependencies "${links}")
      foreach(dep IN LISTS dependencies)
        if(NOT dep IN_LIST ARGN)
          message(FATAL_ERROR "Unexpected architecture dependency: ${target} -> ${dep}")
        endif()
      endforeach()
    endif()
  endforeach()
endfunction()

abcd_check_links(abcd_native)
abcd_check_links(abcd_file)
abcd_check_links(abcd_abc abcd_file)
abcd_check_links(abcd_analysis abcd_abc)
# ReleasePgo splits the MSVC source archive. Both halves have the same
# external dependency contract. Only the first can link the second.
if(TARGET abcd_source_part2)
  abcd_check_links(abcd_source_part2 abcd_analysis abcd_json)
  abcd_check_links(abcd_source abcd_analysis abcd_json abcd_source_part2)
else()
  abcd_check_links(abcd_source abcd_analysis abcd_json)
endif()
abcd_check_links(abcd_structure abcd_source)
abcd_check_links(abcd_corpus abcd_abc abcd_json)

if(BUILD_TESTING)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME architecture_dependencies_test COMMAND "${Python3_EXECUTABLE}"
    -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_architecture.py")
  add_test(NAME architecture_rules_test COMMAND "${Python3_EXECUTABLE}"
    -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/architecture_test.py")
endif()
