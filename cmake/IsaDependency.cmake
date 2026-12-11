# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

# Pinned OpenHarmony-v7.0-Release runtime_core ISA generator inputs.
set(ABCD_ISA_ROOT
    "${CMAKE_SOURCE_DIR}/../arkruntime/arkcompiler/runtime_core/isa"
    CACHE PATH "Pinned runtime_core ISA directory")
set(ABCD_ISA_YAML "${ABCD_ISA_ROOT}/isa.yaml")
set(ABCD_ISA_API "${ABCD_ISA_ROOT}/isapi.rb")
set(ABCD_ISA_GEN "${ABCD_ISA_ROOT}/gen.rb")
# Re-run the pin check on an ordinary build after any generator input changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${ABCD_ISA_YAML}" "${ABCD_ISA_API}" "${ABCD_ISA_GEN}")

foreach(input IN ITEMS
    "${ABCD_ISA_YAML}|690d960793e07d18c94d81a644e916592bb29962c48c7e2f5f48376989f530f9"
    "${ABCD_ISA_API}|d45122d4ab8697812f21eac101ac10f04b314560ec0723bfb44f676206f729ce"
    "${ABCD_ISA_GEN}|43c2ab419deb1090a8a897a1b50ec48d42f0a7a5bcd6a5a6e5b210be1f7902fb")
  string(REPLACE "|" ";" pair "${input}")
  list(GET pair 0 path)
  list(GET pair 1 expected)
  if(NOT EXISTS "${path}")
    message(FATAL_ERROR "Pinned ISA input missing: ${path}")
  endif()
  file(SHA256 "${path}" actual)
  if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Pinned ISA input changed: ${path}")
  endif()
endforeach()

if(ABCD_VERIFY_ISA_ONLY)
  return()
endif()

add_custom_target(abcd_isa_pin_check
  COMMAND ${CMAKE_COMMAND} -DABCD_ISA_ROOT=${ABCD_ISA_ROOT}
          -DABCD_VERIFY_ISA_ONLY=ON -P ${CMAKE_CURRENT_LIST_FILE}
  VERBATIM)

# Ruby only runs the generator on the build host. A cross-architecture
# target does not need a matching Ruby development library.
find_program(Ruby_EXECUTABLE NAMES ruby ruby3.2 REQUIRED NO_CMAKE_FIND_ROOT_PATH)
execute_process(COMMAND "${Ruby_EXECUTABLE}" -e "print RUBY_VERSION"
  OUTPUT_VARIABLE ABCD_RUBY_VERSION RESULT_VARIABLE ABCD_RUBY_RESULT)
if(NOT ABCD_RUBY_RESULT STREQUAL "0" OR NOT ABCD_RUBY_VERSION STREQUAL "3.2.3")
  message(FATAL_ERROR "ABCD requires host Ruby 3.2.3, got '${ABCD_RUBY_VERSION}' from ${Ruby_EXECUTABLE}")
endif()
set(ABCD_ISA_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(ABCD_ISA_OPCODE_HEADER
    "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_isa.h")
set(ABCD_ISA_TABLE
    "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_isa_table.inc")
set(ABCD_ISA_CASES
    "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_isa_cases.inc")
set(ABCD_ISA_FLOW
    "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_isa_flow.inc")
set(ABCD_ACCESS_CATALOG
    "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_access_catalog.inc")
add_custom_command(
  OUTPUT "${ABCD_ISA_OPCODE_HEADER}" "${ABCD_ISA_TABLE}"
         "${ABCD_ISA_CASES}" "${ABCD_ISA_FLOW}" "${ABCD_ACCESS_CATALOG}"
  COMMAND ${CMAKE_COMMAND} -E make_directory
          "${ABCD_ISA_GENERATED_DIR}/abcd/abc"
  COMMAND ${Ruby_EXECUTABLE} "${ABCD_ISA_GEN}"
          -d "${ABCD_ISA_YAML}" -r "${ABCD_ISA_API}"
          -t "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_opcode.h.erb"
          -o "${ABCD_ISA_OPCODE_HEADER}"
  COMMAND ${Ruby_EXECUTABLE} "${ABCD_ISA_GEN}"
          -d "${ABCD_ISA_YAML}" -r "${ABCD_ISA_API}"
          -t "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_table.inc.erb"
          -o "${ABCD_ISA_TABLE}"
  COMMAND ${Ruby_EXECUTABLE} "${ABCD_ISA_GEN}"
          -d "${ABCD_ISA_YAML}" -r "${ABCD_ISA_API}"
          -t "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_cases.inc.erb"
          -o "${ABCD_ISA_CASES}"
  COMMAND ${Ruby_EXECUTABLE} "${ABCD_ISA_GEN}"
          -d "${ABCD_ISA_YAML}" -r "${ABCD_ISA_API}"
          -t "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_flow.inc.erb"
          -o "${ABCD_ISA_FLOW}"
  DEPENDS abcd_isa_pin_check
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/access_catalog.inc.erb"
          "${ABCD_ISA_GEN}" "${ABCD_ISA_API}" "${ABCD_ISA_YAML}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_opcode.h.erb"
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_table.inc.erb"
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_cases.inc.erb"
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_flow.inc.erb"
  COMMAND ${Ruby_EXECUTABLE} "${ABCD_ISA_GEN}"
          -d "${ABCD_ISA_YAML}" -r "${ABCD_ISA_API}"
          -t "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/access_catalog.inc.erb"
          -o "${ABCD_ACCESS_CATALOG}"
  VERBATIM)
add_custom_target(abcd_isa_generated
  DEPENDS "${ABCD_ISA_OPCODE_HEADER}" "${ABCD_ISA_TABLE}"
          "${ABCD_ISA_CASES}" "${ABCD_ISA_FLOW}" "${ABCD_ACCESS_CATALOG}")
add_dependencies(abcd_isa_generated abcd_isa_pin_check)

# Keep inventory-only changes from regenerating the shared Opcode header.
set(ABCD_ISA_CATALOG
    "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_isa_catalog.inc")
add_custom_command(
  OUTPUT "${ABCD_ISA_CATALOG}"
  COMMAND ${CMAKE_COMMAND} -E make_directory
          "${ABCD_ISA_GENERATED_DIR}/abcd/abc"
  COMMAND ${Ruby_EXECUTABLE} "${ABCD_ISA_GEN}"
          -d "${ABCD_ISA_YAML}" -r "${ABCD_ISA_API}"
          -t "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_catalog.inc.erb"
          -o "${ABCD_ISA_CATALOG}"
  DEPENDS abcd_isa_pin_check "${ABCD_ISA_GEN}" "${ABCD_ISA_API}"
          "${ABCD_ISA_YAML}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/isa_catalog.inc.erb"
  VERBATIM)
add_custom_target(abcd_isa_catalog_generated DEPENDS "${ABCD_ISA_CATALOG}")
add_dependencies(abcd_isa_generated abcd_isa_catalog_generated)
