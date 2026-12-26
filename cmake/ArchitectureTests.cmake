# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
# CI may check older sources using the rules from the workflow revision.
get_filename_component(rule_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(ABCD_CHECK_ROOT "${rule_root}" CACHE PATH "Source tree to audit")
add_library(architecture_checks STATIC "${rule_root}/tools/check_architecture.cc")
target_compile_features(architecture_checks PUBLIC cxx_std_20)
target_include_directories(architecture_checks PUBLIC "${rule_root}/tools")
add_executable(check_architecture "${rule_root}/tools/architecture_main.cc")
target_link_libraries(check_architecture PRIVATE architecture_checks)
add_executable(architecture_rules_test "${rule_root}/tests/tools/architecture_test.cc")
target_link_libraries(architecture_rules_test PRIVATE architecture_checks)
add_test(NAME architecture_dependencies_test COMMAND check_architecture "${ABCD_CHECK_ROOT}")
add_test(NAME architecture_rules_test COMMAND architecture_rules_test)
