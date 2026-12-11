# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

set(ABCD_DECODE "${ABCD_FLOW}")
include("${CMAKE_CURRENT_LIST_DIR}/decode_cli.cmake")
execute_process(COMMAND "${ABCD_FIXTURE}" "${root}/fallthrough" --fallthrough-method
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "flow fixture generation failed")
endif()
execute_process(COMMAND "${ABCD_SCAN}" "${root}/flow.json" fixture "${root}/fallthrough"
  RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "flow fixture scan failed")
endif()
execute_process(COMMAND "${ABCD_FLOW}" "${root}/flow.json" fixture "${root}/fallthrough"
  RESULT_VARIABLE status OUTPUT_VARIABLE report ERROR_VARIABLE diagnostic)
if(status EQUAL 0)
  message(FATAL_ERROR "accepted fall-off-end method")
endif()
foreach(key IN ITEMS decoded_methods failed_methods flow_methods failed_flow_methods)
  string(JSON ${key} GET "${report}" ${key})
endforeach()
if(NOT decoded_methods EQUAL 1 OR NOT failed_methods EQUAL 0
    OR NOT flow_methods EQUAL 0 OR NOT failed_flow_methods EQUAL 1)
  message(FATAL_ERROR "flow failure confused with decode failure: ${report}")
endif()
string(JSON stage GET "${report}" results 0 method_failures 0 stage)
if(NOT stage STREQUAL "normal_flow")
  message(FATAL_ERROR "flow diagnostic stage missing: ${report}")
endif()
foreach(kind IN ITEMS mixed-methods mixed-methods-reversed)
  execute_process(COMMAND "${ABCD_FIXTURE}" "${root}/${kind}" "--${kind}"
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "mixed fixture generation failed")
  endif()
  execute_process(COMMAND "${ABCD_SCAN}" "${root}/${kind}.json" fixture "${root}/${kind}"
    RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "mixed fixture scan failed")
  endif()
  execute_process(COMMAND "${ABCD_FLOW}" "${root}/${kind}.json" fixture "${root}/${kind}"
    RESULT_VARIABLE status OUTPUT_VARIABLE report ERROR_VARIABLE diagnostic)
  if(status EQUAL 0)
    message(FATAL_ERROR "mixed failures accepted")
  endif()
  string(JSON outcome GET "${report}" results 0 outcome)
  foreach(key IN ITEMS failed_methods failed_flow_methods)
    string(JSON ${key} GET "${report}" ${key})
  endforeach()
  string(JSON diagnostics LENGTH "${report}" results 0 method_failures)
  if(NOT outcome STREQUAL "body_failure" OR NOT failed_methods EQUAL 1
      OR NOT failed_flow_methods EQUAL 1 OR NOT diagnostics EQUAL 2)
    message(FATAL_ERROR "mixed stages must report earliest failed stage: ${report}")
  endif()
endforeach()
file(REMOVE_RECURSE "${root}")
