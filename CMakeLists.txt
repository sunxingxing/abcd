# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

project(abcd VERSION 1.0.12 LANGUAGES CXX)
cmake_language(DEFER CALL include "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Architecture.cmake")
include(CTest)
option(ABCD_BUILD_TOOLS "Build standalone ABC command-line tools" ON)
option(ABCD_WIN32_MIMALLOC "Use pinned static mimalloc for the Windows CLI" OFF)
option(ABCD_RESOURCE_DIAGNOSTICS "Enable method time and process memory warnings" ON)
option(ABCD_TRACE_EXIT_RECOVERY "Trace emitted block labels and guard evidence to stderr" OFF)
if(ABCD_TRACE_EXIT_RECOVERY)
  add_compile_definitions(ABCD_TRACE_EXIT_RECOVERY)
endif()
if(NOT ABCD_RESOURCE_DIAGNOSTICS)
  add_compile_definitions(ABCD_NO_RESOURCE_DIAGNOSTICS)
endif()
if(BUILD_TESTING)
  include(cmake/TestEnvironment.cmake)
  # Keep both profiles on the same assertions, with independent source oracles.
  function(add_abc_profiles name)
    string(REPLACE "@ABC_PROFILE@" "" baseline "${ARGN}")
    string(REPLACE "@ABC_PROFILE@" "O1/" optimized "${ARGN}")
    string(REPLACE "@ABC_SUFFIX@" "" baseline "${baseline}")
    string(REPLACE "@ABC_SUFFIX@" ".O1" optimized "${optimized}")
    string(REPLACE "@ABC_DASH_SUFFIX@" "" baseline "${baseline}")
    string(REPLACE "@ABC_DASH_SUFFIX@" "-O1" optimized "${optimized}")
    add_test(NAME ${name}_test COMMAND ${baseline})
    add_test(NAME ${name}_o1_test COMMAND ${optimized})
  endfunction()
  function(add_cli_profiles name)
    add_test(NAME ${name}_test COMMAND ${ARGN})
    add_test(NAME ${name}_o1_test COMMAND ${ARGN} O1)
  endfunction()
  find_program(ABCD_NODE_EXECUTABLE node)
endif()
if(WIN32)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
endif()
option(ABCD_SOURCE_REGRESSION "Build the fixed source regression with optimization and assertions" OFF)
include(cmake/RegressionBuild.cmake)
include(cmake/IsaDependency.cmake)

add_library(abcd_native
  src/artifact/factory.cc src/artifact/itanium_name.cc src/elf/image.cc src/abi/aapcs64.cc
  src/arm64/decode.cc src/arm64/memory_decode.cc src/arm64/floating_decode.cc
  src/arm64/vector_decode.cc src/arm64/render.cc src/native/recover.cc src/native/register_values.cc
  src/native/control_layout.cc src/native/open_control.cc src/native/frame_slots.cc src/native/call_index.cc
  src/native/parameter_layout.cc src/native/subobject_layout.cc src/native/stateful_interface.cc
  src/native/return_uses.cc)
target_compile_features(abcd_native PUBLIC cxx_std_20)
target_include_directories(abcd_native PUBLIC include)


add_library(abcd_abc
  src/abc/byte_reader.cc
  src/abc/call_type.cc
  src/abc/concurrent_requests.cc
  src/abc/class_buffer.cc
  src/abc/sendable_fields.cc
  src/abc/control_transfer.cc
  src/abc/debug_info.cc
  src/abc/debug_scopes.cc
  src/abc/frame_layout.cc
  src/abc/header.cc
  src/abc/instruction.cc
  src/abc/literal_array.cc
  src/abc/metadata_cursor.cc
  src/abc/metadata_index.cc
  src/abc/method_body.cc
  src/abc/method_attributes.cc
  src/abc/method_lookup.cc
  src/abc/method_target.cc
  src/abc/method_references.cc
  src/abc/module_info.cc
  src/abc/pool_reference.cc
  src/abc/record_attributes.cc
  src/abc/register_access.cc
  src/abc/string_entity.cc
)
target_compile_features(abcd_abc PUBLIC cxx_std_20)
target_include_directories(abcd_abc PUBLIC include "${ABCD_ISA_GENERATED_DIR}")
add_dependencies(abcd_abc abcd_isa_generated)

find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
if(BUILD_TESTING)
  add_executable(graph_predicate_test tests/unit/graph/predicate_test.cc)
  target_compile_features(graph_predicate_test PRIVATE cxx_std_20)
  target_include_directories(graph_predicate_test PRIVATE include)
  add_test(NAME graph_predicate_test COMMAND graph_predicate_test)
  add_executable(graph_dominance_test tests/unit/graph/dominance_test.cc)
  target_compile_features(graph_dominance_test PRIVATE cxx_std_20)
  target_include_directories(graph_dominance_test PRIVATE include)
  add_test(NAME graph_dominance_test COMMAND graph_dominance_test)
  add_executable(graph_components_test tests/unit/graph/components_test.cc)
  target_compile_features(graph_components_test PRIVATE cxx_std_20)
  target_include_directories(graph_components_test PRIVATE include)
  add_test(NAME graph_components_test COMMAND graph_components_test)
  foreach(suite arm64 itanium_name dynamic_relocations integer_effects integer_use integer_call high_product_algebra member_composition frame_definitions
                local_address dereference element_dereference reloaded_pointer call_pointee return_uses
                recovery_boundaries frontend logical_masks branch_offsets immediate_forms single_offsets pair_offsets memory_alias)
    add_executable(native_${suite}_test tests/native/${suite}_test.cc)
    target_link_libraries(native_${suite}_test PRIVATE abcd_native Threads::Threads)
    add_test(NAME native_${suite}_test COMMAND native_${suite}_test)
  endforeach()
  target_include_directories(native_integer_use_test PRIVATE src/native)
  target_include_directories(native_integer_call_test PRIVATE src/native)
  target_include_directories(native_member_composition_test PRIVATE src/native)
  target_include_directories(native_frame_definitions_test PRIVATE src/native)
endif()
include(cmake/JsonDependency.cmake)
add_library(abcd_file src/corpus/abc_file.cc)
target_compile_features(abcd_file PUBLIC cxx_std_20)
target_include_directories(abcd_file PUBLIC include PRIVATE "${ABCD_ISA_GENERATED_DIR}")
add_dependencies(abcd_file abcd_isa_generated)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  # AbcFile exposes struct stat in its layout, so all consumers must use the
  # same large-file ABI as its open, fstat and pread implementation.
  target_compile_definitions(abcd_file PUBLIC _FILE_OFFSET_BITS=64)
endif()
target_link_libraries(abcd_file PUBLIC OpenSSL::Crypto ZLIB::ZLIB Threads::Threads)
target_link_libraries(abcd_abc PUBLIC abcd_file)
add_library(abcd_analysis src/analysis/normal_flow.cc src/analysis/exception_dispatch.cc src/analysis/dominators.cc src/analysis/scalar.cc)
target_sources(abcd_analysis PRIVATE src/analysis/access_catalog.cc)
target_sources(abcd_analysis PRIVATE src/analysis/argument_window.cc)
target_sources(abcd_analysis PRIVATE src/analysis/argument_inputs.cc)
target_sources(abcd_analysis PRIVATE src/analysis/isa_catalog.cc)
target_sources(abcd_analysis PRIVATE src/analysis/class_method_sites.cc)
target_sources(abcd_analysis PRIVATE src/analysis/function_creation_sites.cc)
target_sources(abcd_analysis PRIVATE src/analysis/creation_site_instructions.cc)
target_sources(abcd_analysis PRIVATE src/analysis/branch_condition.cc)
target_sources(abcd_analysis PRIVATE src/analysis/semantic_ir.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_operands.cc)
target_sources(abcd_analysis PRIVATE src/analysis/call_operands.cc)
target_sources(abcd_analysis PRIVATE src/analysis/operand_view.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_verify.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_flow.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_environment.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_edits.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_simplify.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_phi.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_operand_correspondence.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_rewrite.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_import.cc)
target_sources(abcd_analysis PRIVATE src/analysis/phased_value_import.cc)
target_sources(abcd_analysis PRIVATE src/analysis/phased_value_rules.cc src/analysis/phased_value_check.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_correspondence.cc)
target_sources(abcd_analysis PRIVATE src/analysis/semantic_value_rule.cc)
target_sources(abcd_analysis PRIVATE
)
target_sources(abcd_analysis PRIVATE src/analysis/exception_edge.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_flow.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_ssa.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_value_flow.cc src/analysis/exception_throw_domain.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_environment.cc
  src/analysis/environment_frames.cc src/analysis/environment_frame_observations.cc
  src/analysis/environment_layout_projection.cc
  src/analysis/environment_frame_projection.cc src/analysis/environment_slot_writes.cc
  src/analysis/environment_frame_routes.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_inputs.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_regions.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_locals.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_modules.cc)
target_sources(abcd_analysis PRIVATE src/analysis/exception_captures.cc src/analysis/guarded_reads.cc)
target_sources(abcd_analysis PRIVATE src/analysis/semantic_validation.cc
  src/analysis/cyclic_local_initialization.cc
  src/analysis/semantic_locals.cc)
target_sources(abcd_analysis PRIVATE src/analysis/constant_object.cc)
target_sources(abcd_analysis PRIVATE src/analysis/iterator.cc)
target_sources(abcd_analysis PRIVATE src/analysis/coroutine.cc)
target_sources(abcd_analysis PRIVATE src/analysis/await_region.cc src/analysis/await_catch.cc src/analysis/await_catch_flow.cc src/analysis/raw_event_graph.cc)
target_sources(abcd_analysis PRIVATE src/analysis/completion_relation.cc src/analysis/catch_payload_domain.cc)
target_sources(abcd_analysis PRIVATE src/analysis/iter_result.cc)
target_sources(abcd_analysis PRIVATE src/analysis/rest_arguments.cc)
target_sources(abcd_analysis PRIVATE src/analysis/private_property.cc)
target_sources(abcd_analysis PRIVATE src/analysis/function_creation.cc)
target_sources(abcd_analysis PRIVATE src/analysis/define_instruction.cc)
target_sources(abcd_analysis PRIVATE src/analysis/class_creation.cc)
target_sources(abcd_analysis PRIVATE src/analysis/class_heritage.cc src/analysis/value_heritage.cc)
target_sources(abcd_analysis PRIVATE src/analysis/derived_constructor.cc)
target_sources(abcd_analysis PRIVATE src/analysis/derived_activation.cc)
target_sources(abcd_analysis PRIVATE src/analysis/range_derived_constructor.cc
  src/analysis/range_constructor_protocol.cc)
target_sources(abcd_analysis PRIVATE src/analysis/local_ssa.cc)
target_sources(abcd_analysis PRIVATE src/analysis/method_roles.cc)
target_sources(abcd_analysis PRIVATE src/analysis/creation_binding.cc)
target_sources(abcd_analysis PRIVATE src/analysis/capture_summary.cc)
target_sources(abcd_analysis PRIVATE src/analysis/method_captures.cc)
target_sources(abcd_analysis PRIVATE src/analysis/lexical.cc)
target_sources(abcd_analysis PRIVATE src/analysis/environment_index.cc)
target_sources(abcd_analysis PRIVATE src/analysis/environment_flow.cc src/analysis/environment_renewal.cc)
target_sources(abcd_analysis PRIVATE src/analysis/hole_guard.cc)
target_sources(abcd_analysis PRIVATE src/analysis/indexed_read.cc)
target_sources(abcd_analysis PRIVATE src/analysis/indexed_write.cc)
target_sources(abcd_analysis PRIVATE src/analysis/array_spread.cc)
target_sources(abcd_analysis PRIVATE src/analysis/named_read.cc src/analysis/property_delete.cc)
target_sources(abcd_analysis PRIVATE src/analysis/named_write.cc src/analysis/this_property.cc src/analysis/object_spread.cc src/analysis/object_rest.cc src/analysis/regexp.cc)
target_sources(abcd_analysis PRIVATE src/analysis/own_write.cc)
target_sources(abcd_analysis PRIVATE src/analysis/value_write.cc)
target_sources(abcd_analysis PRIVATE src/analysis/property_write.cc)
target_sources(abcd_analysis PRIVATE src/analysis/property_receiver.cc)
target_sources(abcd_analysis PRIVATE src/analysis/global_access.cc)
target_sources(abcd_analysis PRIVATE src/analysis/module_load.cc)
target_sources(abcd_analysis PRIVATE src/analysis/module_store.cc src/analysis/module_slot_set.cc src/analysis/module_initialization.cc)
target_sources(abcd_analysis PRIVATE src/analysis/ordinary_call.cc)
target_sources(abcd_analysis PRIVATE src/analysis/transparent_rethrow.cc)
target_sources(abcd_analysis PRIVATE src/analysis/skipped_branches.cc)
target_sources(abcd_analysis PRIVATE src/analysis/constructor_call.cc)
target_sources(abcd_analysis PRIVATE src/analysis/named_invocation.cc)
target_sources(abcd_analysis PRIVATE src/analysis/phi_placement.cc src/analysis/iterated_frontier.cc)
target_sources(abcd_analysis PRIVATE src/analysis/binding_liveness.cc)
target_sources(abcd_analysis PRIVATE src/analysis/register_effect.cc)
target_sources(abcd_analysis PRIVATE src/analysis/register_uses.cc)
target_sources(abcd_analysis PRIVATE src/analysis/register_ssa.cc src/analysis/register_rename.cc)
target_sources(abcd_analysis PRIVATE src/analysis/register_value_flow.cc src/analysis/register_value_rule.cc)
target_sources(abcd_analysis PRIVATE src/analysis/object_creation.cc)
target_sources(abcd_analysis PRIVATE src/analysis/array_creation.cc)
target_sources(abcd_analysis PRIVATE src/analysis/block_order.cc)
target_link_libraries(abcd_analysis PUBLIC abcd_abc)
add_library(abcd_source src/source/string_literal.cc src/source/scalar_expression.cc src/source/assignment_values.cc)
target_sources(abcd_source PRIVATE src/source/global_reference.cc)
target_sources(abcd_source PRIVATE src/source/parameter_names.cc src/source/parameter_cell_names.cc)
target_sources(abcd_source PRIVATE src/source/parameter_bindings.cc src/source/parameter_origins.cc)
target_sources(abcd_source PRIVATE src/source/object_buffer.cc src/source/object_descriptors.cc src/source/object_property_order.cc src/source/object_member_placements.cc src/source/object_property_constants.cc src/source/object_installation_ports.cc src/source/object_installation_flow.cc src/source/flow_next_anchors.cc src/source/object_descriptor_file.cc)
target_sources(abcd_source PRIVATE src/source/module_imports.cc)
target_sources(abcd_source PRIVATE src/source/module_exports.cc)
target_sources(abcd_source PRIVATE src/source/record_program.cc src/source/record_source.cc src/source/patch_module.cc)
target_sources(abcd_source PRIVATE src/source/capture_preservation.cc)
target_sources(abcd_source PRIVATE src/source/record_array.cc)
target_sources(abcd_source PRIVATE src/source/record_module_context.cc src/source/module_capture_prefix.cc src/source/phased_capture_prefix.cc)
target_sources(abcd_source PRIVATE src/source/module_enclosure.cc)
target_sources(abcd_source PRIVATE

































)
target_sources(abcd_source PRIVATE src/source/async_completion.cc src/source/async_handlers.cc src/source/register_copy_facts.cc)
target_sources(abcd_source PRIVATE src/source/dynamic_async.cc src/source/entry_literal.cc)
target_sources(abcd_analysis PRIVATE src/analysis/dynamic_async_owner.cc)
target_sources(abcd_source PRIVATE src/source/generator_completion.cc src/source/generator_delegate.cc src/source/generator_delegate_flow.cc src/source/generator_delegate_cleanup.cc src/source/generator_return_pair.cc src/source/generator_async_yield.cc src/source/generator_return_flow.cc)
target_sources(abcd_source PRIVATE src/source/module_binding_name.cc src/source/module_default_export.cc)
target_sources(abcd_source PRIVATE
)
target_sources(abcd_source PRIVATE
)
target_sources(abcd_source PRIVATE src/source/source_route.cc)
target_sources(abcd_source PRIVATE src/source/value_stage.cc)
target_sources(abcd_source PRIVATE src/source/control_plan.cc src/source/forward_layout.cc src/source/forward_control.cc src/source/forward_value_regions.cc src/source/control_forwarding.cc src/source/switch_region.cc src/source/switch_syntax.cc src/source/control_verify.cc src/source/logical_regions.cc src/source/logical_evaluation.cc src/source/joint_selection_use.cc
  src/source/selection_consumer.cc src/source/selection_arm_coverage.cc src/source/selection_construction.cc src/source/construction_dependencies.cc src/source/selection_dependencies.cc src/source/predicate_snapshots.cc src/source/phase_snapshot_reads.cc)
target_sources(abcd_source PRIVATE src/source/control_skeleton_verify.cc)
target_sources(abcd_source PRIVATE src/source/exception_plan.cc)
target_sources(abcd_source PRIVATE src/source/phased_method.cc)
target_sources(abcd_source PRIVATE src/source/phased_creations.cc)
target_sources(abcd_source PRIVATE src/source/exception_control.cc src/source/exception_topology.cc
  src/source/exception_loops.cc src/source/post_close_control.cc src/source/completion_plan.cc src/source/completion_tree.cc
  src/source/hole_protocol.cc)
target_sources(abcd_source PRIVATE src/source/exception_copies.cc src/source/exception_copy_emission.cc src/source/exception_stage_recovery.cc src/source/exception_result_stages.cc)
target_sources(abcd_source PRIVATE src/source/evaluation_shape.cc src/source/evaluation_plan.cc src/source/evaluation_verify.cc src/source/binding_plan.cc)
target_sources(abcd_source PRIVATE src/source/evaluation_liveness.cc)
target_sources(abcd_source PRIVATE src/source/evaluation_aliases.cc src/source/integer_nan.cc)
target_sources(abcd_source PRIVATE src/source/expression_forest.cc src/source/function_tree.cc)
target_sources(abcd_source PRIVATE src/source/expression_copies.cc)
target_sources(abcd_source PRIVATE src/source/tree_structure.cc src/source/tree_scope.cc src/source/tree_origins.cc)
target_sources(abcd_source PRIVATE src/source/tree_flow.cc src/source/original_flow.cc)
target_sources(abcd_source PRIVATE src/source/tree_operands.cc src/source/tree_correspondence_origins.cc src/source/tree_semantics.cc src/source/tree_globals.cc)
target_sources(abcd_source PRIVATE src/source/edge_copies.cc src/source/edge_copy_verify.cc)
target_sources(abcd_source PRIVATE src/source/phi_copies.cc src/source/phi_copy_verify.cc src/source/phi_expression_inputs.cc)
target_sources(abcd_source PRIVATE src/source/tree_edge_flow.cc)
target_sources(abcd_source PRIVATE src/source/loop_forest.cc src/source/for_in_plan.cc src/source/for_in_events.cc src/source/for_in_evaluation.cc src/source/for_in_emission.cc src/source/for_in_recovery.cc src/source/for_of_recovery.cc src/source/exception_forwarding.cc)
target_sources(abcd_source PRIVATE src/source/iterator_keys.cc src/source/iterator_protocol_scan.cc)
target_sources(abcd_source PRIVATE src/source/close_entries.cc src/source/close_completion.cc src/source/close_boundary.cc src/source/close_loop_body.cc src/source/protocol_region_ownership.cc src/source/protocol_topology.cc src/source/protocol_enclosure.cc src/source/protocol_forwarding_recovery.cc src/source/for_of_identity.cc src/source/for_of_iteration.cc src/source/for_of_events.cc src/source/for_of_evaluation.cc src/source/for_of_emission.cc)
target_sources(abcd_source PRIVATE src/source/close_frame_routes.cc)
target_sources(abcd_source PRIVATE src/source/loop_control.cc)
target_sources(abcd_source PRIVATE src/source/loop_exit_corridors.cc)
target_sources(abcd_source PRIVATE src/source/literal_plan.cc
  src/source/array_initialization.cc
  src/source/array_allocation_motion.cc)
target_sources(abcd_source PRIVATE src/source/phased_selections.cc
    src/source/phased_selection_paths.cc src/source/phase_selection_operands.cc src/source/phase_predicate_prefix.cc src/source/phased_object_operands.cc src/source/literal_field_forest.cc src/source/selection_truth.cc)
target_sources(abcd_source PRIVATE src/source/scope_facts.cc src/source/exception_scope_facts.cc src/source/capture_plan.cc src/source/phased_capture_input.cc)
target_sources(abcd_source PRIVATE src/source/cell_plan.cc)
target_sources(abcd_source PRIVATE src/source/cell_lifetime.cc src/source/phased_capture_cells.cc)
target_sources(abcd_source PRIVATE src/source/cell_initialization.cc)
target_sources(abcd_source PRIVATE src/source/cell_evaluation.cc)
target_sources(abcd_source PRIVATE src/source/environment_renewal_binding.cc
  src/source/environment_carry_placement.cc src/source/carried_lifetimes.cc)
target_sources(abcd_source PRIVATE src/source/completion_ports.cc src/source/iterator_continuation.cc src/source/iterator_continuation_recovery.cc src/source/for_of_scope.cc src/source/for_of_scope_control.cc src/source/for_of_scope_recovery.cc)
target_sources(abcd_source PRIVATE src/source/tree_constants.cc src/source/cell_names.cc)
target_sources(abcd_source PRIVATE src/source/carried_slot.cc src/source/carried_declarations.cc src/source/carried_recovery.cc)
target_sources(abcd_source PRIVATE src/source/syntax_resolution.cc src/source/debug_names.cc)
target_sources(abcd_source PRIVATE src/source/derived_value_states.cc src/source/phased_derived_projection.cc src/source/implicit_constructor.cc src/source/constructor_forwarding.cc)
target_sources(abcd_source PRIVATE src/source/effect_order.cc src/source/caller_exit.cc src/source/class_definitions.cc src/source/class_definition_projection.cc src/source/class_key_evaluations.cc src/source/class_key_operands.cc src/source/defined_member_context.cc src/source/class_initializers.cc src/source/class_initializer_projection.cc src/source/class_prototype.cc src/source/class_initializer_file.cc src/source/class_tree_context.cc src/source/constructor_tree_context.cc src/source/derived_projection.cc src/source/class_tree.cc)
target_sources(abcd_source PRIVATE src/source/creation_tree_context.cc src/source/object_creation_context.cc src/source/concurrent_context.cc src/source/sendable_metadata.cc src/source/sendable_class.cc src/source/sendable_types.cc src/source/shared_module.cc src/source/concurrent_completion.cc src/source/concurrent_async.cc src/source/concurrent_directive.cc src/source/concurrent_tree.cc src/source/concurrent_references.cc src/source/concurrent_boundary.cc)
target_sources(abcd_source PRIVATE src/source/rest_ownership.cc)
target_sources(abcd_source PRIVATE src/source/function_input.cc)
target_sources(abcd_source PRIVATE src/source/function_values.cc)
target_sources(abcd_source PRIVATE src/source/function_captures.cc)
target_sources(abcd_source PRIVATE src/source/capture_cells.cc)
target_sources(abcd_source PRIVATE src/source/capture_evaluation.cc)
target_sources(abcd_source PRIVATE src/source/capture_tree.cc)
target_sources(abcd_source PRIVATE src/source/capture_aliases.cc)
target_sources(abcd_source PRIVATE src/source/function_family.cc src/source/lexical_super.cc)
target_sources(abcd_source PRIVATE src/source/family_enclosure.cc src/source/class_names.cc src/source/constructor_spelling.cc src/source/enum_declaration.cc)
target_sources(abcd_source PRIVATE src/source/family_writes.cc src/source/lexical_stores.cc)
target_sources(abcd_source PRIVATE src/source/function_file.cc src/source/local_super.cc src/source/instance_initialization.cc src/source/array_pattern_normalize.cc src/source/protocol_rebase.cc)
target_sources(abcd_source PRIVATE src/source/local_import_branch.cc src/source/frame_entry.cc src/source/stable_frame_children.cc src/source/shared_catch_entry.cc)
target_sources(abcd_source PRIVATE src/source/array_pattern_step.cc src/source/array_pattern_close.cc)
target_sources(abcd_source PRIVATE src/source/phased_parameter_defaults.cc src/source/phased_parameter_signature.cc src/source/phased_function_file.cc src/source/guarded_stores.cc)
target_sources(abcd_source PRIVATE src/source/family_file.cc)
target_sources(abcd_source PRIVATE src/source/family_cells.cc)
target_sources(abcd_source PRIVATE src/source/tree_labels.cc)
target_sources(abcd_source PRIVATE src/source/family_tree.cc src/source/close_frame_selection.cc src/source/close_frame_receivers.cc
  src/source/record_close_frames.cc)
target_sources(abcd_source PRIVATE src/source/prepared_family.cc src/source/creator_classes.cc src/source/class_creator.cc src/source/descendant_classes.cc)
target_sources(abcd_source PRIVATE src/source/instruction_sources.cc)
target_sources(abcd_source PRIVATE src/source/family_emission.cc)
target_sources(abcd_source PRIVATE src/source/family_route_failure.cc)
target_sources(abcd_source PRIVATE src/source/environment_cleanup.cc src/source/cleanup_body.cc src/source/class_self.cc src/source/closed_class_fields.cc src/source/private_class_receiver.cc src/source/closed_values.cc src/source/class_self_order.cc src/source/class_self_initialization.cc src/source/class_self_initialization_file.cc src/source/class_self_scope.cc src/source/class_self_tree.cc src/source/class_self_enclosure.cc src/source/class_inner_scope.cc src/source/class_initialization_ports.cc)
target_sources(abcd_source PRIVATE src/source/cell_defaults.cc src/source/cell_parameter_default.cc)
target_sources(abcd_source PRIVATE src/source/cell_default_proof.cc)
target_sources(abcd_source PRIVATE src/source/module_reads.cc)
target_sources(abcd_source PRIVATE src/source/module_guards.cc src/source/module_state_flow.cc src/source/module_phase_order.cc)
target_sources(abcd_source PRIVATE src/source/phase_evaluation.cc src/source/phase_corridor.cc src/source/phase_composition.cc src/source/literal_event_view.cc src/source/literal_arm_view.cc src/source/constructor_event_view.cc src/source/member_update.cc src/source/numeric_update.cc src/source/numeric_update_recovery.cc)
target_sources(abcd_source PRIVATE src/source/phased_module_guards.cc)
target_sources(abcd_source PRIVATE src/source/module_evaluation.cc)
target_sources(abcd_source PRIVATE src/source/record_tree.cc src/source/record_positions.cc src/source/script_tree.cc src/source/script_scope.cc src/source/commonjs_tree.cc)
if(BUILD_TESTING AND ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE AND
    EXISTS "${ABCD_SDK_COMPILER}")
  add_test(NAME async_module_publication_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_module_publication.mjs
    $<TARGET_FILE:abc_structure> "${ABCD_SDK_COMPILER}")
  add_test(NAME commonjs_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/commonjs.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    "${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME debug_recovery_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_recovery.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME source_provenance_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/source_provenance.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME bundle_entry_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/bundle_entry.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME script_class_globals_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/script_class_globals.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME script_computed_definition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/script_computed_definition.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME computed_object_methods_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/computed_object_methods.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME array_pattern_rest_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_rest.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    "${ABCD_SDK_DISASM}"
    $<TARGET_FILE:array_pattern_acquisition_test>)
  add_test(NAME array_pattern_default_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_default.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME array_pattern_nested_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_nested.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME array_pattern_captured_rest_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_captured_rest.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME array_pattern_guarded_targets_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_guarded_targets.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME short_circuit_argument_stores_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/short_circuit_argument_stores.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME array_pattern_decision_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_decision.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    $<TARGET_FILE:array_pattern_acquisition_test>)
  add_test(NAME array_pattern_loop_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_pattern_loop.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME phased_reference_prefix_boundary_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_reference_prefix_boundary.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME phased_shared_test_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_shared_test_prefix.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME shared_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_literal.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME literal_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_snapshot.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME function_self_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/function_self.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME nested_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_snapshot.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME assignment_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_snapshot.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME predicate_snapshot_order_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/predicate_snapshot_order.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME assignment_control_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_control.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME exception_forward_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_forward.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME phased_receiver_joins_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_receiver_joins.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME lexical_receiver_checks_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lexical_receiver_checks.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME optional_apply_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_apply_arguments.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME optional_suspension_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_suspension_arguments.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME native_close_forward_roots_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/native_close_forward_roots.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME async_empty_try_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_empty_try.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME async_generator_join_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_join.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME property_named_functions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/property_named_functions.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME nested_reference_selections_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_reference_selections.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME phased_predicate_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_predicate_reference.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME completed_before_lookup_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_predicate_reference.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    completed-before-lookup)
  add_test(NAME selected_member_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_member_receiver.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME object_rest_defaults_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/object_rest_defaults.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME object_rest_private_cell_source_test COMMAND isa_object_rest_source_test
    --private-cell $<TARGET_FILE:abc_structure> "${ABCD_SDK_COMPILER}" "${ABCD_NODE_EXECUTABLE}")
  add_test(NAME retained_array_inputs_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_array_inputs.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME entry_object_accessors_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/entry_object_accessors.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME captured_aggregate_defaults_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_aggregate_defaults.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME captured_parameter_expressions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_parameter_expressions.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME nonfinite_parameter_defaults_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nonfinite_parameter_defaults.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME hoisted_default_inputs_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/hoisted_default_inputs.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME default_rest_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/default_rest.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME retained_phase_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_phase_selection.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME staged_literal_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_literal_receiver.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME phase_selection_catch_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phase_selection_catch.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME discarded_field_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/discarded_field_selection.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME postfix_literal_fields_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/postfix_literal_fields.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME joint_literal_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/joint_literal_reference.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME initialized_cell_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/initialized_cell_reference.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME retained_literal_predicate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_literal_predicate.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME phased_capture_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_capture_prefix.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME sendable_function_initialization_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_function_initialization.mjs
    $<TARGET_FILE:record_import_tree_test>
    "${ABCD_SDK_COMPILER}"
    $<TARGET_FILE:abc_structure>)
  add_test(NAME sendable_nested_closures_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_nested_closures.mjs
    $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
  add_test(NAME approximate_frame_boundaries_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/approximate_frames.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  if(EXISTS "${ABCD_SDK_DISASM}")
    add_test(NAME captured_slot_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_slot_prefix.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      "${ABCD_SDK_DISASM}"
      ${CMAKE_CURRENT_BINARY_DIR})
  endif()
  add_test(NAME for_in_body_comparison_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_in_source_tests.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME array_elisions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_elisions.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME captured_conditional_defaults_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_conditional_defaults.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}"
    ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME for_in_protected_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_in_protected.mjs $<TARGET_FILE:abc_structure>
    "${ABCD_SDK_COMPILER}")
endif()
target_sources(abcd_source PRIVATE src/source/module_aliases.cc)
target_sources(abcd_source PRIVATE src/source/module_alias_tree.cc)
target_sources(abcd_source PRIVATE src/source/object_constants.cc)
target_sources(abcd_source PRIVATE src/source/verified_function.cc)
target_sources(abcd_source PRIVATE src/source/function_abi.cc)
target_sources(abcd_source PRIVATE src/source/class_method_emission.cc)
target_sources(abcd_source PRIVATE src/source/parameter_plan.cc)
target_sources(abcd_source PRIVATE src/source/default_candidates.cc src/source/parameter_expression.cc src/source/parameter_expression_discovery.cc src/source/parameter_expression_tree.cc src/source/parameter_expression_flow.cc)
target_sources(abcd_source PRIVATE src/source/default_value_proof.cc)
target_sources(abcd_source PRIVATE src/source/default_body.cc src/source/default_cell_parameter_body.cc src/source/parameter_recovery.cc)
target_sources(abcd_source PRIVATE src/source/call_plan.cc)
target_sources(abcd_source PRIVATE src/source/default_signature.cc src/source/default_signature_verify.cc src/source/default_functions.cc)
target_sources(abcd_source PRIVATE src/source/tree_printer.cc src/source/tree_print_tokens.cc src/source/grouping_plan.cc
  src/source/brace_plan.cc src/source/readable_statements.cc src/source/nullish_syntax.cc src/source/statement_program.cc src/source/loop_syntax.cc src/source/loop_transition.cc src/source/loop_initializer.cc)
target_sources(abcd_source PRIVATE src/source/super_store.cc src/source/template_construction.cc src/source/template_literal.cc src/source/template_tree.cc)
target_sources(abcd_source PRIVATE src/source/loop_declarations.cc src/source/binding_initializer.cc src/source/binding_normalization.cc src/source/recovery_projection.cc src/source/projection_analyses.cc src/source/snapshot_projection.cc src/source/snapshot_retention.cc src/source/source_variables.cc src/source/object_rest_plan.cc src/source/object_rest_surface.cc src/source/array_pattern_surface.cc src/source/regexp_literal.cc src/source/binding_interference.cc src/source/recovery_flow.cc src/source/cell_access.cc src/source/flow_scopes.cc src/source/flow_units.cc src/source/flow_binding_names.cc src/source/source_names.cc src/source/source_name_retirement.cc src/source/flow_liveness.cc src/source/flow_dominance.cc src/source/flow_initializations.cc src/source/flow_initialization_cuts.cc src/source/flow_motion.cc src/source/flow_definitions.cc src/source/flow_constants.cc src/source/flow_copies.cc src/source/flow_kinds.cc src/source/flow_value_states.cc src/source/flow_statements.cc src/source/flow_cycles.cc src/source/definition_elision.cc)
target_sources(abcd_source PRIVATE src/source/evaluation_boolean.cc src/source/storage_coalescing.cc)
target_sources(abcd_source PRIVATE src/source/loop_entry_projection.cc)
target_link_libraries(abcd_source PUBLIC abcd_analysis PRIVATE abcd_json)
target_compile_features(abcd_source PUBLIC cxx_std_20)
target_include_directories(abcd_source PUBLIC include)
add_library(abcd_structure src/structure/record_path.cc src/structure/record_writer.cc
  src/structure/module_writer.cc src/structure/source_identity.cc
  src/structure/package_source.cc)
target_sources(abcd_structure PRIVATE src/structure/debug_writer.cc src/structure/annotation_writer.cc src/structure/dependency_writer.cc)
target_sources(abcd_structure PRIVATE src/structure/scope_writer.cc)
target_sources(abcd_structure PRIVATE src/structure/class_writer.cc)
target_sources(abcd_structure PRIVATE src/structure/property_writer.cc)
target_sources(abcd_structure PRIVATE src/structure/global_writer.cc)
target_link_libraries(abcd_structure PUBLIC abcd_source)
add_library(abcd_corpus
  src/corpus/detect.cc
  src/corpus/manifest.cc
  src/corpus/manifest_json.cc
  src/corpus/manifest_entry.cc
  src/corpus/scan.cc
)
target_link_libraries(abcd_corpus PUBLIC abcd_abc
  PRIVATE OpenSSL::Crypto ZLIB::ZLIB abcd_json)

if(BUILD_TESTING)
  add_library(cli_test_fixture STATIC tests/support/cli_fixture.cc)
  target_compile_features(cli_test_fixture PUBLIC cxx_std_20)
  target_include_directories(cli_test_fixture PUBLIC tests/support)
  if(UNIX AND NOT CMAKE_CROSSCOMPILING)
    add_executable(cli_fixture_test tests/support/cli_fixture_test.cc)
    target_link_libraries(cli_fixture_test PRIVATE cli_test_fixture)
    add_test(NAME cli_fixture_test COMMAND cli_fixture_test)
  endif()
endif()

if(ABCD_BUILD_TOOLS)
  add_library(abcd_process tools/process_limit.cc)
  target_include_directories(abcd_process PUBLIC include)
  target_link_libraries(abcd_process PUBLIC abcd_json)
  target_compile_features(abcd_process PUBLIC cxx_std_20)
  add_executable(abc_semantic tools/abc_semantic.cc
    tools/value_source_inspect.cc tools/record_failure_json.cc tools/family_value_inspect.cc tools/tree_position_json.cc)
  target_link_libraries(abc_semantic PRIVATE abcd_structure abcd_json abcd_process)
  add_executable(abc_structure tools/abc_structure.cc tools/native_export.cc tools/record_failure_json.cc tools/cpu_policy.cc tools/record_pipeline.cc
    tools/record_source_cache.cc)
  set_target_properties(abc_structure PROPERTIES OUTPUT_NAME abcd)
  if(TARGET wsl_es2abc)
    add_dependencies(abc_structure wsl_es2abc)
  endif()
  if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_program(ABCD_NATIVE_CLANG NAMES clang)
    find_program(ABCD_NATIVE_LLD NAMES ld.lld)
    if(ABCD_NATIVE_CLANG AND ABCD_NATIVE_LLD)
      foreach(suite terminal_import indirect_load loader_reading call_dependency reading_exits)
        add_executable(native_${suite}_test tests/native/${suite}_test.cc)
        target_link_libraries(native_${suite}_test PRIVATE cli_test_fixture abcd_json)
        add_dependencies(native_${suite}_test abc_structure)
        add_test(NAME native_${suite}_test COMMAND native_${suite}_test
          $<TARGET_FILE:abc_structure> ${ABCD_NATIVE_CLANG} ${ABCD_NATIVE_LLD})
      endforeach()
    endif()
  endif()
  if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    foreach(suite tail_arguments call_transfer call_frame call_targets call_traps call_relocations
                  call_entries call_windows call_dynamic_entries call_dynamic_images call_relocatable_execution
                  call_unwind_ranges call_cleanup elf_frontend_cli constrained_returns memory_observers frame_paths
                  frontend_dispatch system_registers checked_return_export ordered_memory
                  local_address_export stack_index_execution indexed_reading vector_leaf
                  dereference_export dereference_execution unprivileged_execution prefetch_execution
                  bulk_execution guarded_store_execution
                  sve_length stateful_integer
                  atomic_pair_execution structure_execution stateful_call_export
                  sve_predicate_memory sve_predicate sve_predicate_reads sve_predicate_logic
                  sve_predicate_permute sve_predicate_break sve_predicate_iteration sve_predicate_reverse sve_predicate_unpack sve_while sve_loop sve_frame sve_vector
                  floating_execution integer_parameter_export)
      add_executable(native_${suite}_test tests/native/${suite}_test.cc)
      target_link_libraries(native_${suite}_test PRIVATE cli_test_fixture abcd_json)
      add_dependencies(native_${suite}_test abc_structure)
    endforeach()
    add_test(NAME native_frontend_dispatch_test COMMAND native_frontend_dispatch_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME native_atomic_pair_execution_test COMMAND native_atomic_pair_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    set(structure_execution_args $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER}
      ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc)
    add_test(NAME native_structure_execution_test
      COMMAND native_structure_execution_test ${structure_execution_args})
    add_test(NAME native_structure_big_endian_test
      COMMAND native_structure_execution_test ${structure_execution_args} --big)
    add_test(NAME native_stateful_call_export_test COMMAND native_stateful_call_export_test
      $<TARGET_FILE:abc_structure>)
    target_link_libraries(native_sve_predicate_memory_test PRIVATE OpenSSL::Crypto)
    foreach(suite sve_predicate sve_predicate_logic sve_predicate_permute sve_predicate_break sve_predicate_iteration sve_predicate_reverse sve_predicate_unpack sve_while sve_loop sve_frame sve_vector)
      target_link_libraries(native_${suite}_test PRIVATE OpenSSL::Crypto)
      add_test(NAME native_${suite}_test COMMAND native_${suite}_test
        $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
      set_tests_properties(native_${suite}_test PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
    target_link_libraries(native_sve_predicate_break_test PRIVATE abcd_native)
    target_link_libraries(native_sve_predicate_reverse_test PRIVATE abcd_native)
    target_link_libraries(native_sve_vector_test PRIVATE abcd_native)
    target_link_libraries(native_sve_predicate_unpack_test PRIVATE abcd_native)
    target_link_libraries(native_sve_predicate_reads_test PRIVATE OpenSSL::Crypto)
    add_executable(native_sve_predicate_versions_test tests/native/sve_predicate_versions_test.cc)
    target_link_libraries(native_sve_predicate_versions_test PRIVATE cli_test_fixture)
    add_test(NAME native_sve_predicate_versions_test COMMAND native_sve_predicate_versions_test)
    add_test(NAME native_sve_predicate_reads_test COMMAND native_sve_predicate_reads_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME native_sve_predicate_memory_test COMMAND native_sve_predicate_memory_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME native_floating_execution_test COMMAND native_floating_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_executable(native_integer_parameter_test tests/native/integer_parameter_test.cc)
    target_link_libraries(native_integer_parameter_test PRIVATE abcd_native cli_test_fixture Threads::Threads)
    add_test(NAME native_integer_parameter_test COMMAND native_integer_parameter_test)
    add_executable(native_high_product_test tests/native/high_product_test.cc)
    target_link_libraries(native_high_product_test PRIVATE abcd_native cli_test_fixture Threads::Threads)
    add_test(NAME native_high_product_test COMMAND native_high_product_test)
    add_executable(native_integer_call_recovery_test tests/native/integer_call_recovery_test.cc)
    target_link_libraries(native_integer_call_recovery_test PRIVATE abcd_native cli_test_fixture Threads::Threads)
    add_test(NAME native_integer_call_recovery_test COMMAND native_integer_call_recovery_test)
    add_test(NAME native_integer_parameter_export_test COMMAND native_integer_parameter_export_test
      $<TARGET_FILE:abc_structure>)
    set_tests_properties(native_atomic_pair_execution_test native_stateful_call_export_test
      native_sve_predicate_memory_test native_integer_parameter_test native_integer_parameter_export_test
      native_floating_execution_test native_high_product_test native_sve_predicate_reads_test
      native_sve_predicate_versions_test native_integer_call_recovery_test
      native_structure_execution_test native_structure_big_endian_test
      PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME native_tail_arguments_test COMMAND native_tail_arguments_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc)
    add_test(NAME native_call_transfer_test COMMAND native_call_transfer_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME native_call_frame_test COMMAND native_call_frame_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME native_call_targets_test COMMAND native_call_targets_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc)
    add_test(NAME native_vector_leaf_test COMMAND native_vector_leaf_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME native_indexed_reading_test COMMAND native_indexed_reading_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc)
    add_test(NAME native_call_traps_test COMMAND native_call_traps_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_call_relocations_test COMMAND native_call_relocations_test $<TARGET_FILE:abc_structure>)
    add_test(NAME native_call_entries_test COMMAND native_call_entries_test $<TARGET_FILE:abc_structure>)
    add_test(NAME native_call_dynamic_entries_test COMMAND native_call_dynamic_entries_test
      $<TARGET_FILE:abc_structure>)
    add_test(NAME native_call_dynamic_images_test COMMAND native_call_dynamic_images_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_call_relocatable_execution_test COMMAND native_call_relocatable_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_call_unwind_ranges_test COMMAND native_call_unwind_ranges_test
      $<TARGET_FILE:abc_structure>)
    add_test(NAME native_call_cleanup_test COMMAND native_call_cleanup_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_elf_frontend_cli_test COMMAND native_elf_frontend_cli_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_constrained_returns_test COMMAND native_constrained_returns_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_memory_observers_test COMMAND native_memory_observers_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_frame_paths_test COMMAND native_frame_paths_test $<TARGET_FILE:abc_structure>)
    add_test(NAME native_checked_return_export_test COMMAND native_checked_return_export_test
      $<TARGET_FILE:abc_structure>)
    add_test(NAME native_ordered_memory_versions_test COMMAND native_ordered_memory_test --versions)
    add_test(NAME native_ordered_memory_test COMMAND native_ordered_memory_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_local_address_export_test COMMAND native_local_address_export_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_stack_index_execution_test COMMAND native_stack_index_execution_test
      $<TARGET_FILE:abc_structure>)
    add_test(NAME native_dereference_export_test COMMAND native_dereference_export_test
      $<TARGET_FILE:abc_structure>)
    add_test(NAME native_dereference_execution_test COMMAND native_dereference_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_unprivileged_execution_test COMMAND native_unprivileged_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_prefetch_execution_test COMMAND native_prefetch_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_bulk_execution_test COMMAND native_bulk_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_guarded_store_execution_test COMMAND native_guarded_store_execution_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    add_test(NAME native_call_windows_test COMMAND native_call_windows_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    set_tests_properties(native_call_transfer_test native_call_frame_test native_call_targets_test native_call_traps_test
      native_call_relocations_test native_call_entries_test native_call_windows_test native_call_dynamic_entries_test
      native_call_dynamic_images_test native_call_relocatable_execution_test native_call_unwind_ranges_test
      native_call_cleanup_test native_elf_frontend_cli_test native_constrained_returns_test native_memory_observers_test
      native_frame_paths_test native_checked_return_export_test native_ordered_memory_test
      native_ordered_memory_versions_test
      native_local_address_export_test native_stack_index_execution_test native_indexed_reading_test native_vector_leaf_test
      native_dereference_export_test native_dereference_execution_test native_unprivileged_execution_test
      native_prefetch_execution_test native_bulk_execution_test native_guarded_store_execution_test
      PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(native_call_layout_test
      tests/native/call_layout/driver.cc tests/native/call_layout/programs.cc
      tests/native/call_layout/checks.cc tests/native/call_layout/trace.cc)
    target_link_libraries(native_call_layout_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(native_call_layout_test abc_structure)
    add_test(NAME native_call_layout_test COMMAND native_call_layout_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc)
    foreach(suite IN ITEMS call_layout tail_arguments)
      target_compile_definitions(native_${suite}_test PRIVATE
        ABCD_RUNTIME_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/include")
    endforeach()
    add_executable(native_address_views_test
      tests/native/address_views/driver.cc tests/native/address_views/fields.cc
      tests/native/address_views/indices.cc tests/native/address_views/compare.cc)
    target_include_directories(native_address_views_test PRIVATE include)
    target_link_libraries(native_address_views_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(native_address_views_test abc_structure)
    add_test(NAME native_address_views_test COMMAND native_address_views_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} "${CMAKE_CURRENT_SOURCE_DIR}/include"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc)
    add_test(NAME native_system_registers_test COMMAND native_system_registers_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME native_sve_length_test COMMAND native_sve_length_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER} "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME native_stateful_integer_test COMMAND native_stateful_integer_test
      $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
    set_tests_properties(native_tail_arguments_test native_frontend_dispatch_test native_system_registers_test
      native_sve_length_test native_call_layout_test native_stateful_integer_test native_address_views_test
      PROPERTIES SKIP_RETURN_CODE 77)
    add_library(native_execution_fixture STATIC
      tests/native/quality/guest.cc tests/native/quality/host.cc)
    target_link_libraries(native_execution_fixture PUBLIC abcd_native cli_test_fixture abcd_json)
    target_link_libraries(native_dereference_execution_test PRIVATE native_execution_fixture)
    add_executable(native_address_argument_test tests/native/address_argument_test.cc)
    target_link_libraries(native_address_argument_test PRIVATE abcd_native cli_test_fixture)
    add_test(NAME native_address_argument_test COMMAND native_address_argument_test)
    set_tests_properties(native_address_argument_test PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(native_address_step_test tests/native/address_step_test.cc)
    target_link_libraries(native_address_step_test PRIVATE abcd_native cli_test_fixture Threads::Threads)
    add_test(NAME native_address_step_test COMMAND native_address_step_test)
    set_tests_properties(native_address_step_test PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(native_combined_layout_test tests/native/combined_layout_test.cc)
    target_link_libraries(native_combined_layout_test PRIVATE abcd_native cli_test_fixture Threads::Threads)
    add_test(NAME native_combined_layout_test COMMAND native_combined_layout_test
      "${CMAKE_CURRENT_SOURCE_DIR}/include")
    set_tests_properties(native_combined_layout_test PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(native_parameter_layout_test tests/native/parameter_layout_test.cc)
    target_link_libraries(native_parameter_layout_test PRIVATE abcd_native cli_test_fixture Threads::Threads)
    add_test(NAME native_parameter_layout_test COMMAND native_parameter_layout_test)
    add_executable(native_parameter_layout_export_test tests/native/parameter_layout_export_test.cc)
    target_link_libraries(native_parameter_layout_export_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(native_parameter_layout_export_test abc_structure)
    add_test(NAME native_parameter_layout_export_test COMMAND native_parameter_layout_export_test
      $<TARGET_FILE:abc_structure>)
    set_tests_properties(native_parameter_layout_test native_parameter_layout_export_test
      PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(native_stateful_interface_test tests/native/stateful_interface_test.cc)
    add_executable(native_checked_return_test tests/native/checked_return_test.cc)
    target_link_libraries(native_checked_return_test PRIVATE abcd_native cli_test_fixture)
    add_test(NAME native_checked_return_test COMMAND native_checked_return_test
      "${CMAKE_CXX_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc")
    set_tests_properties(native_checked_return_test PROPERTIES SKIP_RETURN_CODE 77)
    target_link_libraries(native_stateful_interface_test PRIVATE native_execution_fixture)
    add_test(NAME native_stateful_interface_test COMMAND native_stateful_interface_test
      "${CMAKE_CXX_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc")
    add_executable(native_quality_test
      tests/native/quality/quality_test.cc tests/native/quality/examples.cc
      tests/native/quality/assess.cc)
    target_link_libraries(native_quality_test PRIVATE native_execution_fixture)
    add_library(native_readability_fixture STATIC tests/native/applications/readability.cc)
    target_compile_features(native_readability_fixture PUBLIC cxx_std_20)
    target_link_libraries(native_readability_fixture PUBLIC abcd_json PRIVATE OpenSSL::Crypto)
    add_executable(native_readability_test tests/native/applications/readability_test.cc)
    target_link_libraries(native_readability_test PRIVATE native_readability_fixture)
    add_test(NAME native_readability_test COMMAND native_readability_test)
    add_executable(native_open_trace_test tests/native/applications/open_trace_test.cc)
    target_link_libraries(native_open_trace_test PRIVATE native_execution_fixture)
    add_test(NAME native_open_trace_test COMMAND native_open_trace_test)
    add_executable(native_application_test tests/native/applications/application_test.cc)
    target_link_libraries(native_application_test PRIVATE native_execution_fixture native_readability_fixture)
    add_dependencies(native_application_test abc_structure)
    function(add_native_application name application report)
      add_test(NAME ${name} COMMAND native_application_test
        $<TARGET_FILE:abc_structure> "${CMAKE_CXX_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/native"
        "${CMAKE_CURRENT_BINARY_DIR}/${report}-$<CONFIG>.json" ${application})
      set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
    endfunction()
    add_native_application(native_application_test ledger native-applications)
    add_native_application(native_route_application_test routes native-routes)
    set(ABCD_RECOVERY_BASELINE "" CACHE FILEPATH "Optional trusted recovery benchmark executable")
    if(ABCD_RECOVERY_BASELINE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
      add_executable(recovery_candidate tests/bench/recovery.cc)
      target_include_directories(recovery_candidate PRIVATE src)
      target_link_libraries(recovery_candidate PRIVATE abcd_native abcd_structure abcd_corpus abcd_process Threads::Threads)
      add_executable(recovery_comparison_test tests/bench/comparison.cc)
      target_link_libraries(recovery_comparison_test PRIVATE cli_test_fixture OpenSSL::Crypto)
      add_dependencies(recovery_comparison_test recovery_candidate native_application_test)
      add_test(NAME recovery_abc_workers_test COMMAND recovery_comparison_test
        --abc-workers $<TARGET_FILE:recovery_candidate> "${CMAKE_CURRENT_SOURCE_DIR}/tests")
      set_tests_properties(recovery_abc_workers_test PROPERTIES ENVIRONMENT "ABCD_CACHE_DIR=off")
      add_test(NAME recovery_comparison_test COMMAND recovery_comparison_test
        "${ABCD_RECOVERY_BASELINE}" $<TARGET_FILE:recovery_candidate>
        $<TARGET_FILE:native_application_test> "${CMAKE_CURRENT_SOURCE_DIR}/tests")
      set_tests_properties(recovery_comparison_test PROPERTIES
        ENVIRONMENT "ABCD_CACHE_DIR=off" RESOURCE_LOCK recovery_measurement)
    endif()
    add_test(NAME native_quality_test COMMAND native_quality_test
      "${CMAKE_CXX_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_state.inc"
      "${CMAKE_CURRENT_BINARY_DIR}/native-quality-$<CONFIG>.json")
    set_tests_properties(native_quality_test native_stateful_interface_test PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  include(cmake/ReleasePgo.cmake)
  # Packaged binaries report the revision of the configured source checkout.
  find_package(Git QUIET)
  if(Git_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
      OUTPUT_VARIABLE ABCD_BUILD_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  endif()
  if(NOT ABCD_BUILD_REVISION MATCHES "^[0-9a-f]+$")
    set(ABCD_BUILD_REVISION "source-archive")
  endif()
  foreach(tool IN ITEMS abc_structure abc_semantic)
    target_compile_definitions(${tool} PRIVATE
      ABCD_VERSION="${PROJECT_VERSION}"
      ABCD_BUILD_REVISION="${ABCD_BUILD_REVISION}")
  endforeach()
  install(TARGETS abc_structure RUNTIME DESTINATION bin)
  install(FILES include/abcd/native/address_array.h include/abcd/native/guest_field.h
          include/abcd/native/guest_subobject.h
          DESTINATION include/abcd/native)
  install(FILES LICENSE NOTICE DESTINATION .)
  install(FILES docs/licenses/llvm-19.1.7.txt docs/licenses/nlohmann-json-MIT.txt
          DESTINATION licenses)
  target_link_libraries(abc_structure PRIVATE abcd_native abcd_structure abcd_corpus abcd_json abcd_process Threads::Threads)
  if(MSVC)
    # Match the reserve used by secondary record workers for the caller.
    target_link_options(abc_structure PRIVATE /STACK:8388608)
    if(ABCD_WIN32_MIMALLOC)
      include(cmake/WindowsAllocator.cmake)
    endif()
  endif()
  add_executable(abc_capability tools/abc_capability.cc)
  target_link_libraries(abc_capability PRIVATE abcd_source abcd_json abcd_process)
  add_executable(abc_scan tools/abc_scan.cc)
  target_link_libraries(abc_scan PRIVATE abcd_corpus abcd_json abcd_process)
  add_library(abcd_inspection tools/corpus_inspection.cc tools/method_inspection.cc tools/reference_inspection.cc tools/module_inspection.cc)
  target_sources(abcd_inspection PRIVATE tools/environment_inspection.cc)
  target_sources(abcd_inspection PRIVATE tools/creation_inspection.cc)
  target_link_libraries(abcd_inspection PUBLIC abcd_corpus PRIVATE abcd_json abcd_source abcd_process)
  add_executable(abc_index tools/abc_index.cc)
  target_link_libraries(abc_index PRIVATE abcd_inspection)
  add_executable(abc_decode tools/abc_decode.cc)
  target_link_libraries(abc_decode PRIVATE abcd_inspection)
  add_executable(abc_flow tools/abc_flow.cc)
  target_link_libraries(abc_flow PRIVATE abcd_inspection)
  add_executable(abc_exceptions tools/abc_exceptions.cc)
  target_link_libraries(abc_exceptions PRIVATE abcd_inspection)
  add_executable(abc_references tools/abc_references.cc)
  target_link_libraries(abc_references PRIVATE abcd_inspection)
  add_executable(abc_modules tools/abc_modules.cc)
  target_link_libraries(abc_modules PRIVATE abcd_inspection)
  add_executable(abc_dominators tools/abc_dominators.cc)
  target_link_libraries(abc_dominators PRIVATE abcd_inspection)
  add_executable(abc_frames tools/abc_frames.cc)
  target_link_libraries(abc_frames PRIVATE abcd_inspection)
  add_executable(abc_environments tools/abc_environments.cc)
  target_link_libraries(abc_environments PRIVATE abcd_inspection)
  add_executable(abc_creations tools/abc_creations.cc)
  target_link_libraries(abc_creations PRIVATE abcd_inspection)
endif()

option(ABCD_BIG_ABC_REGRESSION "Enable optional large-input regressions" OFF)
set(ABCD_LOCAL_TEST_SUITE "" CACHE FILEPATH "Trusted local CMake file registering additional CTest cases")
if(BUILD_TESTING)
  include(tests/support/source/generated_fixture.cmake)
  add_library(source_fixture STATIC tests/support/source/generated_fixture.cc)
  target_link_libraries(source_fixture PUBLIC cli_test_fixture abcd_json PRIVATE OpenSSL::Crypto)
  add_executable(source_fixture_publisher tests/support/source/publish_fixture.cc)
  target_link_libraries(source_fixture_publisher PRIVATE source_fixture)
  add_executable(generated_fixture_test tests/support/source/generated_fixture_test.cc)
  target_link_libraries(generated_fixture_test PRIVATE source_fixture OpenSSL::Crypto)
  add_dependencies(generated_fixture_test source_fixture_publisher)
  add_test(NAME generated_fixture_test COMMAND generated_fixture_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/source/generated_fixture.cmake"
    $<TARGET_FILE:source_fixture_publisher>)
  add_executable(common_integer_constraints_test tests/unit/graph/integer_constraints_test.cc)
  target_compile_features(common_integer_constraints_test PRIVATE cxx_std_20)
  target_include_directories(common_integer_constraints_test PRIVATE include)
  add_test(NAME common_integer_constraints_test COMMAND common_integer_constraints_test)
  add_executable(common_effects_test tests/unit/graph/effects_test.cc)
  target_link_libraries(common_effects_test PRIVATE abcd_analysis abcd_native)
  add_test(NAME common_effects_test COMMAND common_effects_test)
  add_executable(snapshot_operands_test tests/unit/analysis/snapshot_operands_test.cc)
  target_include_directories(snapshot_operands_test PRIVATE src/analysis tests/support)
  target_link_libraries(snapshot_operands_test PRIVATE abcd_analysis)
  add_test(NAME snapshot_operands_test COMMAND snapshot_operands_test)
  add_executable(source_reachability_test tests/unit/source/source_reachability_test.cc)
  target_include_directories(source_reachability_test PRIVATE tests/support)
  target_link_libraries(source_reachability_test PRIVATE abcd_source)
  add_test(NAME source_reachability_test COMMAND source_reachability_test)
  add_executable(semantic_reachability_test tests/unit/analysis/semantic_reachability_test.cc)
  target_include_directories(semantic_reachability_test PRIVATE tests/support)
  target_link_libraries(semantic_reachability_test PRIVATE abcd_analysis)
  add_test(NAME semantic_reachability_test COMMAND semantic_reachability_test)
  add_executable(argument_snapshot_test tests/unit/analysis/argument_snapshot_test.cc)
  target_include_directories(argument_snapshot_test PRIVATE tests/support)
  target_link_libraries(argument_snapshot_test PRIVATE abcd_analysis)
  add_test(NAME argument_snapshot_test COMMAND argument_snapshot_test)
  add_executable(argument_window_test tests/unit/analysis/argument_window_test.cc)
  target_include_directories(argument_window_test PRIVATE tests/support)
  target_link_libraries(argument_window_test PRIVATE abcd_analysis)
  add_test(NAME argument_window_test COMMAND argument_window_test)
  add_executable(access_catalog_test tests/unit/analysis/access_catalog_test.cc)
  add_executable(isa_coverage_test tests/unit/analysis/isa_coverage_test.cc)
  target_include_directories(isa_coverage_test PRIVATE tests/support)
  target_link_libraries(isa_coverage_test PRIVATE abcd_analysis)
  add_test(NAME isa_coverage_test COMMAND isa_coverage_test)
  add_executable(call_spread_semantics_test tests/unit/analysis/call_spread_semantics_test.cc)
  target_link_libraries(call_spread_semantics_test PRIVATE abcd_analysis)
  add_test(NAME call_spread_semantics_test COMMAND call_spread_semantics_test)
  add_executable(call_spread_test tests/unit/source/call_spread_test.cc)
  target_link_libraries(call_spread_test PRIVATE abcd_source)
  add_test(NAME call_spread_test COMMAND call_spread_test)
  add_test(NAME construct_spread_scale_test COMMAND call_spread_test)
  add_executable(dynamic_import_test tests/unit/source/dynamic_import_test.cc)
  target_link_libraries(dynamic_import_test PRIVATE abcd_source)
  add_test(NAME dynamic_import_test COMMAND dynamic_import_test)
  add_test(NAME dynamic_import_scale_test COMMAND dynamic_import_test)
  add_executable(name_setting_literal_test tests/unit/source/name_setting_literal_test.cc)
  target_link_libraries(name_setting_literal_test PRIVATE abcd_source)
  add_test(NAME name_setting_literal_test COMMAND name_setting_literal_test)
  add_executable(name_setting_test tests/unit/analysis/name_setting_test.cc)
  target_include_directories(name_setting_test PRIVATE tests/support)
  target_link_libraries(name_setting_test PRIVATE abcd_source)
  add_test(NAME name_setting_test COMMAND name_setting_test)
  add_executable(non_executable_test tests/unit/analysis/non_executable_test.cc)
  target_include_directories(non_executable_test PRIVATE tests/support src/analysis)
  target_link_libraries(non_executable_test PRIVATE abcd_analysis)
  add_test(NAME non_executable_test COMMAND non_executable_test)
  if(ABCD_BUILD_TOOLS)
    add_executable(isa_coverage_probe tests/support/isa/coverage_probe.cc)
    add_library(isa_event_correspondence STATIC tests/support/isa/event_correspondence.cc
      tests/support/isa/occurrence_writer.cc tests/support/isa/evidence_artifact.cc)
    target_link_libraries(isa_event_correspondence PUBLIC abcd_json cli_test_fixture ZLIB::ZLIB
      PRIVATE OpenSSL::Crypto)
    add_executable(isa_event_correspondence_test tests/support/isa/event_correspondence_test.cc)
    target_link_libraries(isa_event_correspondence_test PRIVATE isa_event_correspondence)
    add_dependencies(isa_event_correspondence_test isa_coverage_probe abc_structure)
    add_abc_profiles(isa_event_correspondence isa_event_correspondence_test
      $<TARGET_FILE:isa_coverage_probe> $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/member_expression_defaults/@ABC_PROFILE@defaults.abc")
    target_include_directories(isa_coverage_probe PRIVATE tools)
    target_link_libraries(isa_coverage_probe PRIVATE abcd_source abcd_analysis abcd_corpus abcd_json abcd_process)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME grouping_bytecode_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/grouping_bytecode_test.py)
    add_test(NAME isa_deprecated_evidence_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/deprecated_variants_test.py)
    add_test(NAME isa_current_evidence_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/current_variants_test.py)
    add_test(NAME isa_property_evidence_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/property_variants_test.py)
    add_library(isa_coverage_support STATIC tests/isa/coverage_matrix.cc tests/isa/oracle_import.cc)
    target_link_libraries(isa_coverage_support PUBLIC isa_event_correspondence)
    add_executable(isa_constructed_branches_test tests/isa/constructed_branches_test.cc)
    target_link_libraries(isa_constructed_branches_test PRIVATE isa_coverage_support abcd_analysis)
    add_dependencies(isa_constructed_branches_test abc_structure isa_coverage_probe abc_semantic)
    set(ABCD_ETS_INTERPRETER
        "${CMAKE_CURRENT_SOURCE_DIR}/references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp"
        CACHE FILEPATH "Pinned ets_runtime interpreter source for non-executable branch evidence")
    set(branch_args $<TARGET_FILE:abc_structure> $<TARGET_FILE:isa_coverage_probe>
        "${CMAKE_CURRENT_SOURCE_DIR}" "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/abcd/abc/generated_isa.h" $<TARGET_FILE:abc_semantic>)
    add_test(NAME isa_constructed_branches_test COMMAND isa_constructed_branches_test
      ${branch_args} --runtime "${ABCD_ETS_INTERPRETER}")
    add_test(NAME isa_constructed_branches_sdk_test COMMAND isa_constructed_branches_test
      ${branch_args} --sdk-only)
    add_executable(isa_oracle_coverage tests/isa/oracle_coverage.cc)
    target_link_libraries(isa_oracle_coverage PRIVATE isa_coverage_support)
    add_dependencies(isa_oracle_coverage abc_structure isa_coverage_probe)
    add_executable(isa_oracle_import_test tests/isa/oracle_import_test.cc)
    target_link_libraries(isa_oracle_import_test PRIVATE isa_coverage_support)
    add_test(NAME isa_oracle_import_test COMMAND isa_oracle_import_test)
    add_test(NAME isa_environment_renewal_source_test COMMAND ${CMAKE_COMMAND} -E env
      "ABCD_STRUCTURE=$<TARGET_FILE:abc_structure>" ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/environment_renewal_test.py)
    if(ABCD_NODE_EXECUTABLE)
      add_executable(isa_phase_nested_callees_source_test tests/isa/phase_nested_callees_test.cc)
      target_link_libraries(isa_phase_nested_callees_source_test PRIVATE cli_test_fixture abcd_json)
      add_dependencies(isa_phase_nested_callees_source_test abc_structure)
      add_test(NAME isa_phase_nested_callees_source_test COMMAND isa_phase_nested_callees_source_test
        $<TARGET_FILE:abc_structure> "${ABCD_NODE_EXECUTABLE}")
      foreach(suite IN ITEMS module_entry_try guarded_imports protected_conditions long_forms
                             phased_static_fields descendant_derived guarded_module_writes
                             module_guard_copies module_this self_classes
                             module_creation_states phased_accessors entry_cell_defaults
                             selection_arguments await_continuation optimized_for_of
                             phased_selections promise_copy async_promise_copies
                             statement_decision_copies captured_static_classes concurrent_result
                             derived operators async_generators wide_ops derived_control local_classes
                             async_arguments for_in_rhs deferred_stores captured_loop_bindings
                             control_shapes for_of_user_try inherited_modules const_assignment
                             phased_classes instance_fields object_methods for_of_scopes
                             loop_corridors phased_member_calls guarded_catch_payload iterator_continuation
                             phased_defaults array_patterns computed_literals construct_spread generators
                             computed_names dynamic_import module_namespace normalized_protocols
                             global_scripts global_evidence throw_evidence misc_evidence single_pass)
        if(suite MATCHES "^(global|throw|misc)_evidence$")
          set(target "isa_${suite}_test")
        else()
          set(target "isa_${suite}_source_test")
        endif()
        add_executable(${target} tests/isa/${suite}_test.cc)
        target_link_libraries(${target} PRIVATE isa_coverage_support)
        add_dependencies(${target} abc_structure isa_coverage_probe)
        set(module_args $<TARGET_FILE:abc_structure> $<TARGET_FILE:isa_coverage_probe>
          "${CMAKE_CURRENT_SOURCE_DIR}" "${ABCD_NODE_EXECUTABLE}")
        add_test(NAME ${target} COMMAND ${target} ${module_args})
        if(suite MATCHES "^(global|throw|misc)_evidence$")
          add_test(NAME isa_${suite}_sdk_test COMMAND ${target} ${module_args} --sdk-only)
          set_tests_properties(isa_${suite}_sdk_test PROPERTIES SKIP_RETURN_CODE 77)
        elseif(suite MATCHES "^(construct_spread|computed_names|dynamic_import|module_namespace|global_scripts)$")
          add_test(NAME isa_${suite}_scale_test COMMAND ${target} ${module_args} --scale-only)
          set_tests_properties(isa_${suite}_scale_test PROPERTIES SKIP_RETURN_CODE 77)
        endif()
        if(suite STREQUAL "array_patterns" OR suite STREQUAL "construct_spread")
          add_test(NAME isa_${suite}_compiler_test COMMAND ${target} ${module_args} --compiler-only)
          set_tests_properties(isa_${suite}_compiler_test PROPERTIES SKIP_RETURN_CODE 77)
        elseif(suite STREQUAL "computed_literals")
          add_test(NAME isa_computed_literals_sdk_test COMMAND ${target} ${module_args} --sdk-only)
          set_tests_properties(isa_computed_literals_sdk_test PROPERTIES SKIP_RETURN_CODE 77)
        endif()
      endforeach()
    endif()
    add_test(NAME isa_compiled_sources_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/compiled_sources_test.py)
    add_test(NAME isa_cyclic_derived_receivers_source_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/compiled_sources_test.py CompiledSources.test_cyclic_derived_receivers)
    add_test(NAME isa_explicit_super_branches_source_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/compiled_sources_test.py CompiledSources.test_explicit_super_branches)
    if(ABCD_NODE_EXECUTABLE)
      add_executable(isa_deprecated_source_test tests/isa/deprecated_source_test.cc)
      target_link_libraries(isa_deprecated_source_test PRIVATE isa_coverage_support)
      add_dependencies(isa_deprecated_source_test abc_structure isa_coverage_probe isa_global_scripts_source_test)
      add_test(NAME isa_deprecated_source_test COMMAND isa_deprecated_source_test ${module_args}
        "${CMAKE_CURRENT_BINARY_DIR}/generated/abcd/abc/generated_isa.h"
        $<TARGET_FILE:isa_global_scripts_source_test>)
    endif()
    add_test(NAME isa_completion_ports_source_test COMMAND ${CMAKE_COMMAND} -E env
      ABCD_SOURCE_TOOL=$<TARGET_FILE:abc_structure> ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/isa/completion_ports_test.py)
    add_executable(environment_renewal_scale_test tests/isa/environment_renewal_scale_test.cc)
    target_link_libraries(environment_renewal_scale_test PRIVATE cli_test_fixture abcd_json)
    if(TARGET wsl_es2abc)
      add_dependencies(environment_renewal_scale_test wsl_es2abc)
    endif()
    add_test(NAME environment_renewal_scale_test COMMAND environment_renewal_scale_test
      $<TARGET_FILE:environment_renewal_test>)
    add_test(NAME isa_environment_renewal_scale_o1_test COMMAND environment_renewal_scale_test
      $<TARGET_FILE:environment_renewal_test> --opt-level 1)
    add_test(NAME isa_derived_phases_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_phases.mjs $<TARGET_FILE:abc_structure>)
    target_sources(isa_coverage_support PRIVATE tests/isa/node_evidence.cc)
    function(add_isa_recovery_test suite fixtures)
      set(target "isa_${suite}${ARGV2}_test")
      add_executable(${target} tests/isa/${suite}_test.cc)
      target_link_libraries(${target} PRIVATE isa_coverage_support)
      add_dependencies(${target} abc_structure isa_coverage_probe abc_scan abc_decode)
      if(ABCD_NODE_EXECUTABLE)
        set(args $<TARGET_FILE:abc_structure> $<TARGET_FILE:isa_coverage_probe>
            $<TARGET_FILE:abc_scan> $<TARGET_FILE:abc_decode>
            "${CMAKE_CURRENT_BINARY_DIR}/generated/abcd/abc/generated_isa.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/${fixtures}" "${ABCD_NODE_EXECUTABLE}")
        add_test(NAME ${target} COMMAND ${target} ${args})
        add_test(NAME isa_${suite}_sdk_test COMMAND ${target} ${args} --sdk-only)
        set_tests_properties(isa_${suite}_sdk_test PROPERTIES SKIP_RETURN_CODE 77)
        if(suite STREQUAL "object_proto")
          add_test(NAME isa_object_proto_scale_test COMMAND ${target} ${args} --scale-only)
          set_tests_properties(isa_object_proto_scale_test PROPERTIES SKIP_RETURN_CODE 77)
        elseif(suite STREQUAL "templates" OR suite STREQUAL "object_rest")
          add_test(NAME isa_${suite}_compiler_test COMMAND ${target} ${args} --compiler-only)
          set_tests_properties(isa_${suite}_compiler_test PROPERTIES SKIP_RETURN_CODE 77)
        endif()
      endif()
    endfunction()
    add_isa_recovery_test(native_frame native_frame)
    add_isa_recovery_test(recovery_variants recovery)
    add_isa_recovery_test(verified_variants verified)
    add_isa_recovery_test(super_stores super_stores _source)
    add_isa_recovery_test(object_proto object_proto _source)
    add_isa_recovery_test(wide_calls wide_calls _source)
    add_isa_recovery_test(templates templates _source)
    add_isa_recovery_test(object_spread object_spread _source)
    add_isa_recovery_test(regexp regexp _source)
    add_isa_recovery_test(object_rest object_rest _source)
    if(ABCD_NODE_EXECUTABLE)
      add_executable(isa_module_entry_input_test tests/isa/module_entry_input_test.cc)
      target_link_libraries(isa_module_entry_input_test PRIVATE isa_coverage_support)
      add_dependencies(isa_module_entry_input_test abc_structure isa_coverage_probe)
      add_test(NAME isa_module_entry_input_test COMMAND isa_module_entry_input_test
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:isa_coverage_probe>
        "${CMAKE_CURRENT_BINARY_DIR}/generated/abcd/abc/generated_isa.h" "${ABCD_NODE_EXECUTABLE}")
    endif()
    add_executable(isa_coverage_matrix_test tests/isa/coverage_matrix_test.cc)
    target_link_libraries(isa_coverage_matrix_test PRIVATE isa_coverage_support)
    add_dependencies(isa_coverage_matrix_test isa_coverage_probe)
    add_test(NAME isa_coverage_matrix_test COMMAND isa_coverage_matrix_test
      $<TARGET_FILE:isa_coverage_probe>
      ${CMAKE_CURRENT_BINARY_DIR}/generated/abcd/abc/generated_isa.h
      # The non-executable JEQ variant is refused raw; the following ordinary
      # instructions in the same method continue. (Generator protocol
      # instructions are now accounted for by NormalizeGenerator.)
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/branches/jeq_v8_imm8.abc
      "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()
  add_executable(isa_catalog_test tests/unit/analysis/isa_catalog_test.cc)
  target_include_directories(isa_catalog_test PRIVATE tests/support)
  target_link_libraries(isa_catalog_test PRIVATE abcd_analysis)
  add_test(NAME isa_catalog_test COMMAND isa_catalog_test)
  target_include_directories(access_catalog_test PRIVATE tests/support)
  target_link_libraries(access_catalog_test PRIVATE abcd_analysis)
  add_test(NAME access_catalog_test COMMAND access_catalog_test)
  add_executable(catalog_guard_test tests/integration/catalog_guard_test.cc)
  target_link_libraries(catalog_guard_test PRIVATE cli_test_fixture)
  foreach(catalog isa access)
    add_test(NAME ${catalog}_catalog_guard_test COMMAND catalog_guard_test
      ${catalog} "${Ruby_EXECUTABLE}" "${ABCD_ISA_ROOT}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/${catalog}_catalog.inc.erb")
  endforeach()
  add_executable(exception_candidates EXCLUDE_FROM_ALL tests/tools/exception_candidates.cc tests/tools/exception_family_probe.cc tools/tree_position_json.cc)
  target_link_libraries(exception_candidates PRIVATE abcd_source abcd_corpus abcd_json)
  add_executable(record_path_test tests/unit/structure/record_path_test.cc)
  target_link_libraries(record_path_test PRIVATE abcd_structure)
  add_test(NAME record_path_test COMMAND record_path_test)
  add_executable(module_writer_test tests/unit/structure/module_writer_test.cc)
  target_include_directories(module_writer_test PRIVATE src/structure)
  target_link_libraries(module_writer_test PRIVATE abcd_structure)
  add_test(NAME module_writer_test COMMAND module_writer_test)
  add_executable(debug_info_test tests/unit/abc/debug_info_test.cc)
  target_link_libraries(debug_info_test PRIVATE abcd_abc)
  add_test(NAME debug_info_test COMMAND debug_info_test)
  add_executable(debug_scopes_test tests/unit/abc/debug_scopes_test.cc)
  target_link_libraries(debug_scopes_test PRIVATE abcd_abc)
  add_test(NAME debug_scopes_test COMMAND debug_scopes_test)
  add_executable(class_buffer_test tests/unit/abc/class_buffer_test.cc)
  target_link_libraries(class_buffer_test PRIVATE abcd_abc)
  add_test(NAME class_buffer_test COMMAND class_buffer_test)
  add_executable(sendable_fields_test tests/unit/abc/sendable_fields_test.cc)
  target_link_libraries(sendable_fields_test PRIVATE abcd_abc)
  add_test(NAME sendable_fields_test COMMAND sendable_fields_test)
  add_executable(class_creation_test tests/unit/analysis/class_creation_test.cc)
  target_link_libraries(class_creation_test PRIVATE abcd_analysis)
  add_test(NAME class_creation_test COMMAND class_creation_test)
  add_executable(rest_arguments_test tests/unit/analysis/rest_arguments_test.cc)
  target_include_directories(rest_arguments_test PRIVATE tests/support)
  target_link_libraries(rest_arguments_test PRIVATE abcd_analysis)
  add_test(NAME rest_arguments_test COMMAND rest_arguments_test)
  add_executable(class_heritage_test tests/unit/analysis/class_heritage_test.cc)
  target_include_directories(class_heritage_test PRIVATE tests/support)
  target_link_libraries(class_heritage_test PRIVATE abcd_analysis)
  add_test(NAME class_heritage_test COMMAND class_heritage_test)
  add_executable(method_roles_test tests/unit/analysis/method_roles_test.cc)
  target_include_directories(method_roles_test PRIVATE tests/support)
  target_link_libraries(method_roles_test PRIVATE abcd_analysis)
  add_test(NAME method_roles_test COMMAND method_roles_test)
  add_executable(own_write_test tests/unit/analysis/own_write_test.cc)
  add_executable(property_write_test tests/unit/analysis/property_write_test.cc)
  target_link_libraries(property_write_test PRIVATE abcd_analysis)
  add_test(NAME property_write_test COMMAND property_write_test)
  add_executable(global_access_test tests/unit/analysis/global_access_test.cc)
  add_executable(module_load_test tests/unit/analysis/module_load_test.cc)
  add_executable(module_store_test tests/unit/analysis/module_store_test.cc)
  target_link_libraries(module_store_test PRIVATE abcd_analysis)
  add_test(NAME module_store_test COMMAND module_store_test)
  target_link_libraries(module_load_test PRIVATE abcd_analysis)
  add_test(NAME module_load_test COMMAND module_load_test)
  add_executable(regexp_literal_test tests/unit/source/regexp_literal_test.cc)
  target_link_libraries(regexp_literal_test PRIVATE abcd_source abcd_json)
  add_test(NAME regexp_literal_test COMMAND regexp_literal_test)
  add_test(NAME regexp_literal_scale_test COMMAND regexp_literal_test)
  add_executable(object_rest_test tests/unit/source/object_rest_test.cc)
  target_link_libraries(object_rest_test PRIVATE abcd_source)
  add_test(NAME object_rest_test COMMAND object_rest_test)
  add_test(NAME object_rest_scale_test COMMAND object_rest_test)
  add_executable(object_spread_semantics_test tests/unit/analysis/object_spread_test.cc)
  target_link_libraries(object_spread_semantics_test PRIVATE abcd_analysis)
  add_test(NAME object_spread_semantics_test COMMAND object_spread_semantics_test)
  add_executable(array_spread_test tests/unit/analysis/array_spread_test.cc)
  target_include_directories(array_spread_test PRIVATE tests/support)
  target_link_libraries(array_spread_test PRIVATE abcd_analysis)
  add_test(NAME array_spread_test COMMAND array_spread_test)
  target_link_libraries(global_access_test PRIVATE abcd_analysis)
  add_test(NAME global_access_test COMMAND global_access_test)
  add_executable(property_receiver_test tests/unit/analysis/property_receiver_test.cc)
  target_link_libraries(property_receiver_test PRIVATE abcd_analysis)
  add_test(NAME property_receiver_test COMMAND property_receiver_test)
  target_link_libraries(own_write_test PRIVATE abcd_analysis)
  add_test(NAME own_write_test COMMAND own_write_test)
  add_executable(class_writer_test tests/unit/structure/class_writer_test.cc)
  target_include_directories(class_writer_test PRIVATE src/structure)
  target_link_libraries(class_writer_test PRIVATE abcd_structure abcd_json)
  add_test(NAME class_writer_test COMMAND class_writer_test)
  add_executable(derived_constructor_test
    tests/unit/analysis/derived_constructor_test.cc)
  target_link_libraries(derived_constructor_test PRIVATE abcd_analysis)
  add_test(NAME derived_constructor_test COMMAND derived_constructor_test)
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    add_executable(derived_constructor_sample_test
      tests/integration/derived_constructor_sample.cc)
    target_link_libraries(derived_constructor_sample_test PRIVATE abcd_analysis)
    add_test(NAME derived_constructor_sample_test
      COMMAND derived_constructor_sample_test
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
    if(ABCD_BUILD_TOOLS)
      # Route admission CLI regressions (T00 corrections R1/R5/R6):
      # specification only, NOT executed during the user's test pause.
      add_test(NAME source_route_cli_test COMMAND ${CMAKE_COMMAND}
        "-DABCD_SEMANTIC=$<TARGET_FILE:abc_semantic>"
        "-DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>"
        "-DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/source_route_cli.cmake)
      add_test(NAME family_source_cli_test COMMAND ${CMAKE_COMMAND}
        "-DABCD_SEMANTIC=$<TARGET_FILE:abc_semantic>"
        "-DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/family_source_cli.cmake)
    endif()
  endif()
  add_executable(capture_summary_test tests/unit/analysis/capture_summary_test.cc)
  target_link_libraries(capture_summary_test PRIVATE abcd_analysis)
  add_test(NAME capture_summary_test COMMAND capture_summary_test)
  add_executable(capture_rebase_test tests/unit/analysis/capture_rebase_test.cc)
  target_link_libraries(capture_rebase_test PRIVATE abcd_analysis)
  add_test(NAME capture_rebase_test COMMAND capture_rebase_test)
  add_executable(creation_binding_test tests/unit/analysis/creation_binding_test.cc)
  target_link_libraries(creation_binding_test PRIVATE abcd_analysis)
  add_test(NAME creation_binding_test COMMAND creation_binding_test)
  add_executable(capture_demand_test tests/unit/analysis/capture_demand_test.cc)
  target_link_libraries(capture_demand_test PRIVATE abcd_analysis)
  add_test(NAME capture_demand_test COMMAND capture_demand_test)
  add_executable(method_lookup_test tests/unit/abc/method_lookup_test.cc)
  target_link_libraries(method_lookup_test PRIVATE abcd_abc)
  add_test(NAME method_lookup_test COMMAND method_lookup_test)
  add_executable(environment_renewal_test tests/unit/analysis/environment_renewal_test.cc)
  if(ABCD_BUILD_TOOLS)
    add_executable(for_of_performance_test tests/integration/for_of_performance_test.cc)
    target_link_libraries(for_of_performance_test PRIVATE isa_event_correspondence)
    add_dependencies(for_of_performance_test abc_structure)
    add_test(NAME for_of_performance_test COMMAND for_of_performance_test
      $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O0.abc 404)
    add_test(NAME completion_ports_performance_test COMMAND for_of_performance_test
      $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/ports-O0.abc 579)
  endif()
  add_executable(completion_ports_test tests/unit/source/completion_ports_test.cc)
  target_link_libraries(completion_ports_test PRIVATE abcd_source abcd_corpus abcd_json)
  target_compile_definitions(completion_ports_test PRIVATE ABCD_COMPLETION_PORTS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/ports-O0.abc")
  add_test(NAME completion_ports_test COMMAND completion_ports_test)
  add_test(NAME completion_ports_o1_test COMMAND completion_ports_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/ports-O1.abc)
  add_test(NAME completion_ports_ordinary_try_test COMMAND completion_ports_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/ports-O0.abc caught)
  add_test(NAME completion_ports_ordinary_try_o1_test COMMAND completion_ports_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/ports-O1.abc caught)
  foreach(optimization IN ITEMS 0 1 2)
    add_test(NAME completion_ports_retained_cleanup_O${optimization}_test COMMAND completion_ports_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/retained_cleanup-O${optimization}.abc
      run 0 retained-cleanup)
    add_test(NAME completion_ports_retained_close_return_O${optimization}_test COMMAND completion_ports_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/retained_close_return-O${optimization}.abc
      run 0 retained-return)
    add_test(NAME completion_ports_unproved_retained_return_O${optimization}_test COMMAND completion_ports_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/post_close_inner_catch-O${optimization}.abc
      run 0 unproved-retained-return)
    add_test(NAME completion_ports_relay_gate_O${optimization}_test COMMAND completion_ports_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/relay_closed_gate-O${optimization}.abc
      run 0 relay-gate)
    add_test(NAME completion_ports_nested_relay_gate_O${optimization}_test COMMAND completion_ports_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/nested_relay_closed_gate-O${optimization}.abc
      run 0 nested-relay-gate)
    foreach(method IN ITEMS replaceReturn replaceWithThrow)
      add_test(NAME completion_ports_${method}_O${optimization}_test COMMAND completion_ports_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/replaced_close_return-O${optimization}.abc
        ${method} 0 replacement-return)
    endforeach()
    foreach(method IN ITEMS overrideFromFor overrideFromWhile)
      add_test(NAME completion_ports_${method}_O${optimization}_test COMMAND completion_ports_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/terminal_close_return-O${optimization}.abc
        ${method} 0 closed-return)
    endforeach()
    foreach(method IN ITEMS forwarded forwardedBranch forwardedTwice)
      add_test(NAME completion_ports_${method}_O${optimization}_test COMMAND completion_ports_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/forwarded_close-O${optimization}.abc
        ${method} 0 forward)
    endforeach()
  endforeach()
  add_test(NAME completion_ports_scale_test COMMAND completion_ports_test --scale)
  target_link_libraries(environment_renewal_test PRIVATE abcd_source abcd_corpus)
  if(TARGET environment_renewal_scale_test)
    add_dependencies(environment_renewal_scale_test environment_renewal_test)
  endif()
  target_compile_definitions(environment_renewal_test PRIVATE ABCD_ENVIRONMENT_RENEWAL_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/environment_renewal/renewal-O0.abc")
  add_test(NAME environment_renewal_test COMMAND environment_renewal_test)
  add_test(NAME environment_renewal_o1_test COMMAND environment_renewal_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/environment_renewal/renewal-O1.abc)
  add_executable(phased_carry_topology_test tests/unit/source/phased_carry_topology_test.cc)
  target_include_directories(phased_carry_topology_test PRIVATE tests/support)
  target_link_libraries(phased_carry_topology_test PRIVATE abcd_source abcd_corpus)
  add_test(NAME phased_carry_topology_test COMMAND phased_carry_topology_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/environment_renewal")
  add_executable(environment_flow_test tests/unit/analysis/environment_flow_test.cc)
  target_link_libraries(environment_flow_test PRIVATE abcd_analysis)
  add_test(NAME environment_flow_test COMMAND environment_flow_test)
  add_executable(environment_index_test tests/unit/analysis/environment_index_test.cc)
  target_link_libraries(environment_index_test PRIVATE abcd_analysis)
  add_test(NAME environment_index_test COMMAND environment_index_test)
  add_executable(print_memory_test tests/unit/source/print_memory_test.cc)
  target_link_libraries(print_memory_test PRIVATE abcd_source)
  add_test(NAME print_memory_test COMMAND print_memory_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME readable_census_test COMMAND ${ABCD_NODE_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/readable_census.mjs" --self-test)
    add_test(NAME grouping_census_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/grouping_census.mjs --self-test)
    add_test(NAME grouping_tokens_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/grouping_tokens.mjs)
  endif()
  add_executable(readable_statements_test tests/unit/source/readable_statements_test.cc)
  target_include_directories(readable_statements_test PRIVATE src/source)
  target_link_libraries(readable_statements_test PRIVATE abcd_source)
  add_test(NAME readable_statements_test COMMAND readable_statements_test)
  add_executable(brace_plan_test tests/unit/source/brace_plan_test.cc)
  target_include_directories(brace_plan_test PRIVATE src/source)
  target_link_libraries(brace_plan_test PRIVATE abcd_source)
  add_test(NAME brace_plan_test COMMAND brace_plan_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME brace_print_node_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/brace_print.mjs $<TARGET_FILE:brace_plan_test>)
  endif()
  add_executable(grouping_census_probe tests/support/source/grouping_census_probe.cc)
  target_link_libraries(grouping_census_probe PRIVATE abcd_source abcd_json)
  add_executable(grouping_print_test tests/unit/source/grouping_print_test.cc)
  target_link_libraries(grouping_print_test PRIVATE abcd_source)
  add_test(NAME grouping_print_test COMMAND grouping_print_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME grouping_print_node_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/grouping_print.mjs $<TARGET_FILE:grouping_print_test>)
  endif()
  add_executable(lexical_super_test tests/unit/source/lexical_super_test.cc)
  target_link_libraries(lexical_super_test PRIVATE abcd_source)
  add_test(NAME lexical_super_test COMMAND lexical_super_test)
  add_executable(grouping_family_test tests/unit/source/grouping_family_test.cc)
  target_link_libraries(grouping_family_test PRIVATE abcd_source abcd_json)
  add_test(NAME grouping_family_test COMMAND grouping_family_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME grouping_family_node_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/grouping_family.mjs $<TARGET_FILE:grouping_family_test>)
  endif()
  add_executable(grouping_plan_test tests/unit/source/grouping_plan_test.cc)
  target_link_libraries(grouping_plan_test PRIVATE abcd_source)
  add_test(NAME grouping_plan_test COMMAND grouping_plan_test)
  add_executable(tree_print_failure_test tests/unit/source/tree_print_failure_test.cc tools/record_failure_json.cc)
  target_link_libraries(tree_print_failure_test PRIVATE abcd_source abcd_json)
  add_test(NAME tree_print_failure_test COMMAND tree_print_failure_test)
  add_executable(script_scope_test tests/unit/source/script_scope_test.cc)
  target_link_libraries(script_scope_test PRIVATE abcd_source)
  add_test(NAME script_scope_test COMMAND script_scope_test)
  add_test(NAME script_scope_scale_test COMMAND script_scope_test)
  add_executable(source_route_test tests/unit/source/source_route_test.cc)
  add_executable(value_operands_test tests/unit/analysis/value_operands_test.cc)
  target_include_directories(value_operands_test PRIVATE src/analysis)
  target_link_libraries(value_operands_test PRIVATE abcd_analysis)
  add_test(NAME value_operands_test COMMAND value_operands_test)
  add_executable(call_operands_test tests/unit/analysis/call_operands_test.cc)
  target_include_directories(call_operands_test PRIVATE src/analysis)
  target_link_libraries(call_operands_test PRIVATE abcd_analysis)
  add_test(NAME call_operands_test COMMAND call_operands_test)
  add_executable(value_uses_test tests/unit/analysis/value_uses_test.cc)
  target_link_libraries(value_uses_test PRIVATE abcd_analysis)
  add_test(NAME value_uses_test COMMAND value_uses_test)
  add_executable(value_import_test tests/unit/analysis/value_import_test.cc)
  add_executable(value_simplify_test tests/unit/analysis/value_simplify_test.cc)
  add_executable(value_flow_test tests/unit/analysis/value_flow_test.cc)
  add_executable(value_phi_test tests/unit/analysis/value_phi_test.cc)
  add_executable(control_terminal_test tests/unit/source/control_terminal_test.cc)
  target_link_libraries(control_terminal_test PRIVATE abcd_source abcd_json)
  add_test(NAME control_terminal_test COMMAND control_terminal_test)
  add_executable(switch_region_test tests/unit/source/switch_region_test.cc)
  target_link_libraries(switch_region_test PRIVATE abcd_source)
  add_test(NAME switch_region_test COMMAND switch_region_test)
  add_executable(forward_tree_test tests/unit/source/forward_tree_test.cc tools/tree_position_json.cc)
  target_include_directories(forward_tree_test PRIVATE tests/support)
  target_link_libraries(forward_tree_test PRIVATE abcd_source abcd_json)
  add_test(NAME forward_tree_test COMMAND forward_tree_test)
  add_executable(forward_layout_test tests/unit/source/forward_layout_test.cc)
  target_link_libraries(forward_layout_test PRIVATE abcd_source abcd_json)
  add_test(NAME forward_layout_test COMMAND forward_layout_test)
  add_executable(control_forwarding_test tests/unit/source/control_forwarding_test.cc)
  target_link_libraries(control_forwarding_test PRIVATE abcd_source)
  add_test(NAME control_forwarding_test COMMAND control_forwarding_test)
  add_executable(control_shared_terminal_test tests/unit/source/control_shared_terminal_test.cc)
  target_link_libraries(control_shared_terminal_test PRIVATE abcd_source)
  add_test(NAME control_shared_terminal_test COMMAND control_shared_terminal_test)
  add_executable(control_decision_test tests/unit/source/control_decision_test.cc)
  target_link_libraries(control_decision_test PRIVATE abcd_source abcd_json)
  add_test(NAME control_decision_test COMMAND control_decision_test)
  add_executable(control_plan_test tests/unit/source/control_plan_test.cc)
  add_executable(handler_extent_test tests/unit/analysis/handler_extent_test.cc)
  target_link_libraries(handler_extent_test PRIVATE abcd_analysis)
  target_include_directories(handler_extent_test PRIVATE tests/support)
  add_test(NAME handler_extent_test COMMAND handler_extent_test)
  add_executable(exception_module_copies_test tests/unit/analysis/exception_module_copies_test.cc)
  target_link_libraries(exception_module_copies_test PRIVATE abcd_analysis)
  target_include_directories(exception_module_copies_test PRIVATE tests/support)
  add_test(NAME exception_module_copies_test COMMAND exception_module_copies_test)
  add_executable(inactive_exception_test tests/unit/source/inactive_exception_test.cc)
  target_link_libraries(inactive_exception_test PRIVATE abcd_source abcd_json)
  target_include_directories(inactive_exception_test PRIVATE tests/support)
  add_test(NAME inactive_exception_test COMMAND inactive_exception_test)
  add_executable(exception_plan_test tests/unit/source/exception_plan_test.cc)
  target_link_libraries(exception_plan_test PRIVATE abcd_source)
  target_include_directories(exception_plan_test PRIVATE tests/support)
  add_test(NAME exception_plan_test COMMAND exception_plan_test)
  add_executable(await_catch_flow_probe tests/unit/analysis/await_catch_flow_probe.cc)
  target_link_libraries(await_catch_flow_probe PRIVATE abcd_source abcd_json)
  add_executable(completion_relation_abc_test tests/unit/analysis/completion_relation_abc_test.cc)
  add_executable(catch_payload_domain_test tests/unit/analysis/catch_payload_domain_test.cc)
  target_link_libraries(catch_payload_domain_test PRIVATE abcd_analysis)
  target_include_directories(catch_payload_domain_test PRIVATE tests/support)
  add_test(NAME catch_payload_domain_test COMMAND catch_payload_domain_test)
  add_executable(close_outcome_test tests/unit/source/close_outcome_test.cc)
  target_link_libraries(close_outcome_test PRIVATE abcd_source abcd_json)
  target_include_directories(close_outcome_test PRIVATE tests/support)
  add_test(NAME close_outcome_test COMMAND close_outcome_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/main.abc")
  add_test(NAME close_outcome_o1_test COMMAND close_outcome_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/O1/main.abc" --o1)
  add_executable(record_close_frames_test tests/unit/source/record_close_frames_test.cc)
  target_link_libraries(record_close_frames_test PRIVATE abcd_source)
  target_include_directories(record_close_frames_test PRIVATE tests/support)
  add_test(NAME record_close_frames_test COMMAND record_close_frames_test)
  add_executable(close_loop_body_test tests/unit/source/close_loop_body_test.cc)
  target_link_libraries(close_loop_body_test PRIVATE abcd_source)
  target_include_directories(close_loop_body_test PRIVATE tests/support)
  add_test(NAME close_loop_body_test COMMAND close_loop_body_test)
  add_executable(close_boundary_test tests/unit/source/close_boundary_test.cc)
  target_link_libraries(close_boundary_test PRIVATE abcd_source)
  target_include_directories(close_boundary_test PRIVATE tests/support)
  add_test(NAME close_boundary_test COMMAND close_boundary_test)
  add_executable(close_completion_probe tests/unit/source/close_completion_probe.cc)
  target_link_libraries(close_completion_probe PRIVATE abcd_source abcd_json)
  target_include_directories(close_completion_probe PRIVATE tests/support)
  foreach(api IN ITEMS 12 18)
    if(api EQUAL 12)
      set(awaited_methods 367 395 423 451)
    else()
      set(awaited_methods 412 440 468 496)
    endif()
    foreach(opt IN ITEMS 0 1 2)
      foreach(method IN LISTS awaited_methods)
        set(test_name "iterator_awaited_api${api}_o${opt}_${method}")
        add_test(NAME ${test_name} COMMAND close_completion_probe
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/awaited_iteration/api${api}-o${opt}.abc"
          ${method} --awaited-iteration --async)
        set_tests_properties(${test_name} PROPERTIES PASS_REGULAR_EXPRESSION
          "awaited iteration verified steps=1 closes=[1-9][0-9]* rejections=[1-9][0-9]* preserved-throws=[1-9]")
      endforeach()
    endforeach()
  endforeach()
  add_executable(single_pass_test tests/unit/source/single_pass_test.cc)
  target_link_libraries(single_pass_test PRIVATE abcd_source abcd_json)
  target_include_directories(single_pass_test PRIVATE tests/support)
  target_compile_definitions(single_pass_test PRIVATE
    ABCD_SINGLE_PASS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/single_pass/once-O0.abc")
  foreach(padding 100 200 201 400 800)
    add_test(NAME single_pass_scale_${padding}_o1_test COMMAND single_pass_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/single_pass/once-O1.abc" onceSync ${padding})
  endforeach()
  add_test(NAME single_pass_o1_test COMMAND single_pass_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/single_pass/once-O1.abc")
  foreach(variation registers copies split)
    add_test(NAME single_pass_${variation}_o1_test COMMAND single_pass_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/single_pass/once-O1.abc" onceSync 0 ${variation})
  endforeach()
  add_test(NAME single_pass_test COMMAND single_pass_test)
  add_test(NAME single_pass_scale_test COMMAND single_pass_test --scale)
  foreach(variation registers copies split)
    add_test(NAME single_pass_${variation}_test COMMAND single_pass_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/single_pass/once-O0.abc" onceSync 0 ${variation})
  endforeach()
  add_executable(iterator_continuation_test tests/unit/source/iterator_continuation_test.cc)
  target_link_libraries(iterator_continuation_test PRIVATE abcd_source abcd_json)
  target_include_directories(iterator_continuation_test PRIVATE tests/support)
  target_compile_definitions(iterator_continuation_test PRIVATE
    ABCD_ITERATOR_CONTINUATION_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O0.abc")
  foreach(padding 100 200 201 400 800)
    add_test(NAME iterator_continuation_scale_${padding}_o1_test COMMAND iterator_continuation_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O1.abc" choose ${padding})
  endforeach()
  add_test(NAME iterator_continuation_o1_test COMMAND iterator_continuation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O1.abc")
  foreach(variation registers copies split)
    add_test(NAME iterator_continuation_${variation}_o1_test COMMAND iterator_continuation_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O1.abc" choose 0 ${variation})
  endforeach()
  add_test(NAME iterator_continuation_test COMMAND iterator_continuation_test)
  add_test(NAME iterator_continuation_scale_test COMMAND iterator_continuation_test --scale)
  add_test(NAME iterator_continuation_registers_test COMMAND iterator_continuation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O0.abc" choose 0 registers)
  add_test(NAME iterator_continuation_copies_test COMMAND iterator_continuation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O0.abc" choose 0 copies)
  add_test(NAME iterator_continuation_split_test COMMAND iterator_continuation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/iterator_continuation/choose-O0.abc" choose 0 split)
  add_executable(for_of_tree_test tests/unit/source/for_of_tree_test.cc)
  target_link_libraries(for_of_tree_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_tree_test PRIVATE tests/support)
  add_test(NAME for_of_tree_test COMMAND for_of_tree_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME for_of_tree_node_test COMMAND ${ABCD_NODE_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_tree.mjs" $<TARGET_FILE:for_of_tree_test>)
  endif()
  add_executable(for_of_cell_lifetime_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(for_of_cell_lifetime_test PRIVATE
    ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_FOR_OF_DRAFT=1 ABCD_TEST_FOR_OF_CELLS=1)
  target_link_libraries(for_of_cell_lifetime_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_cell_lifetime_test PRIVATE tests/support)
  add_abc_profiles(for_of_cell_lifetime for_of_cell_lifetime_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_cells/@ABC_PROFILE@cells.abc" 396)
  add_abc_profiles(for_of_cell_lifetime_scale for_of_cell_lifetime_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_cells/@ABC_PROFILE@cells.abc" 396 --scale)
  add_abc_profiles(for_of_cell_lifetime_variants for_of_cell_lifetime_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_cells/@ABC_PROFILE@cells.abc" 396 --variants)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME for_of_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_cells.mjs"
      $<TARGET_FILE:abc_structure> "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_cells")
  endif()
  add_executable(for_of_draft_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(for_of_draft_test PRIVATE ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_FOR_OF_DRAFT=1)
  target_link_libraries(for_of_draft_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_draft_test PRIVATE tests/support)
  if(EXISTS "${ABCD_APP_SAMPLES}/harmonysample/projects/UI/CustomAnimationTab/artifacts/entry/default/default/modules/modules.abc")
    add_test(NAME for_of_draft_test COMMAND for_of_draft_test
      "${ABCD_APP_SAMPLES}/harmonysample/projects/UI/CustomAnimationTab/artifacts/entry/default/default/modules/modules.abc" 7171)
  endif()
  add_executable(iteration_context_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(iteration_context_test PRIVATE ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_ITERATION_CONTEXT=1)
  target_link_libraries(iteration_context_test PRIVATE abcd_source abcd_json)
  target_include_directories(iteration_context_test PRIVATE tests/support)
  set(context_dir "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iteration_context")
  foreach(profile IN ITEMS original O1)
    if(profile STREQUAL "original")
      set(context_input "${context_dir}/main.abc")
      set(context_suffix "")
    else()
      set(context_input "${context_dir}/O1/main.abc")
      set(context_suffix "_o1")
    endif()
    add_test(NAME iteration_context${context_suffix}_test COMMAND iteration_context_test "${context_input}" 395)
    add_test(NAME iteration_context_scale${context_suffix}_test COMMAND iteration_context_test "${context_input}" 395 --scale)
    add_test(NAME iteration_context_variants${context_suffix}_test COMMAND iteration_context_test "${context_input}" 395 --variants)
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME iteration_context_cli${context_suffix}_test COMMAND "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iteration_context.mjs" $<TARGET_FILE:abc_structure>
        "${context_input}" $<TARGET_FILE:abc_semantic> "${context_dir}/main.js")
    endif()
  endforeach()
  add_executable(for_of_selection_test tests/unit/source/for_of_iteration_test.cc)
  add_executable(enumeration_composition_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(enumeration_composition_test PRIVATE
    ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_FOR_OF_DRAFT=1 ABCD_TEST_ENUMERATION_COMPOSITION=1)
  target_link_libraries(enumeration_composition_test PRIVATE abcd_source abcd_json)
  target_include_directories(enumeration_composition_test PRIVATE tests/support)
  foreach(mode IN ITEMS unit scale variants)
    set(enumeration_mode)
    if(NOT mode STREQUAL "unit")
      set(enumeration_mode "--${mode}")
    endif()
    add_test(NAME enumeration_composition_${mode}_test COMMAND enumeration_composition_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/enumeration_composition/main.abc"
      411 ${enumeration_mode})
    add_test(NAME enumeration_composition_${mode}_o1_test COMMAND enumeration_composition_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/enumeration_composition/O1/main.abc"
      411 ${enumeration_mode})
  endforeach()
  add_executable(retained_decision_prefix_test tests/unit/source/decision_selection_prefix_test.cc)
  target_compile_definitions(retained_decision_prefix_test PRIVATE ABCD_TEST_RETAINED_DECISION_PREFIX=1)
  target_link_libraries(retained_decision_prefix_test PRIVATE abcd_source)
  target_include_directories(retained_decision_prefix_test PRIVATE tests/support)
  add_test(NAME retained_decision_prefix_test COMMAND retained_decision_prefix_test)
  add_executable(number_identity_test tests/unit/source/number_identity_test.cc)
  target_link_libraries(number_identity_test PRIVATE abcd_source)
  target_include_directories(number_identity_test PRIVATE tests/support)
  add_test(NAME number_identity_test COMMAND number_identity_test)
  add_executable(for_of_local_transfer_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(for_of_local_transfer_test PRIVATE
    ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_FOR_OF_DRAFT=1 ABCD_TEST_LOCAL_TRANSFER=1)
  target_link_libraries(for_of_local_transfer_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_local_transfer_test PRIVATE tests/support)
  foreach(mode IN ITEMS unit scale variants)
    set(local_transfer_mode)
    if(NOT mode STREQUAL "unit")
      set(local_transfer_mode "--${mode}")
    endif()
    add_test(NAME for_of_local_transfer_${mode}_test COMMAND for_of_local_transfer_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/enumeration_composition/local_transfer.abc"
      405 ${local_transfer_mode})
    add_test(NAME for_of_local_transfer_${mode}_o1_test COMMAND for_of_local_transfer_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/enumeration_composition/O1/local_transfer.abc"
      405 ${local_transfer_mode})
  endforeach()
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME enumeration_composition_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/enumeration_composition.mjs" $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/enumeration_composition")
  endif()
  if(ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
    add_test(NAME enumeration_exhaustion_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/enumeration_exhaustion.mjs" $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/enumeration_composition/exhaustion.js")
  endif()
  target_compile_definitions(for_of_selection_test PRIVATE ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_FOR_OF_DRAFT=1 ABCD_TEST_FOR_OF_SELECTION=1)
  target_link_libraries(for_of_selection_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_selection_test PRIVATE tests/support)
  if(ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
    add_test(NAME for_of_caught_iteration_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_caught_iteration.mjs" $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try/caught_iteration.js")
    add_test(NAME for_of_mixed_catch_saves_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_mixed_catch_saves.mjs" $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME class_capture_iteration_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_capture_iteration.mjs" $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME for_of_enumeration_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_enumeration.mjs" $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}")
    if(EXISTS "${ABCD_SDK_DISASM}")
      add_test(NAME caller_cleanup_crossing_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/caller_cleanup_crossing.mjs" $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${ABCD_SDK_DISASM}")
    endif()
    add_test(NAME for_of_enclosing_loop_environment_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_enclosing_break.mjs" --compile $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}")
  endif()
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME for_of_composition_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_composition.mjs" $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_composition")
    add_test(NAME for_of_user_try_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_user_try.mjs"
      $<TARGET_FILE:abc_structure> "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try")
    add_test(NAME for_of_multiple_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_multiple.mjs"
      $<TARGET_FILE:abc_structure> "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple")
    add_test(NAME for_of_nested_key_source_test COMMAND "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_nested_key.mjs"
      $<TARGET_FILE:abc_structure> "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_nested_key")
  endif()
  add_abc_profiles(for_of_user_try_member_draft for_of_draft_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try/member@ABC_SUFFIX@.abc" 425)
  add_abc_profiles(for_of_user_try_member_variants for_of_evaluation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try/member@ABC_SUFFIX@.abc" 425 --variants)
  add_abc_profiles(for_of_user_try_draft for_of_draft_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try/main@ABC_SUFFIX@.abc" 419 --private-relay)
  add_abc_profiles(for_of_user_try_scale for_of_evaluation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try/main@ABC_SUFFIX@.abc" 419 --scale)
  add_abc_profiles(for_of_user_try_variants for_of_evaluation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try/main@ABC_SUFFIX@.abc" 419 --variants)
  add_abc_profiles(for_of_multiple_draft for_of_draft_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple/multi@ABC_SUFFIX@.abc" 420)
  add_abc_profiles(for_of_multiple for_of_evaluation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple/multi@ABC_SUFFIX@.abc" 420)
  add_abc_profiles(for_of_multiple_scale for_of_evaluation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple/multi@ABC_SUFFIX@.abc" 420 --scale)
  add_abc_profiles(for_of_multiple_variants for_of_evaluation_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple/multi@ABC_SUFFIX@.abc" 420 --variants)
  add_executable(for_of_evaluation_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(for_of_evaluation_test PRIVATE ABCD_TEST_FOR_OF_EVALUATION=1)
  target_link_libraries(for_of_evaluation_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_evaluation_test PRIVATE tests/support)
  add_executable(for_of_async_evaluation_test tests/unit/source/for_of_iteration_test.cc)
  target_compile_definitions(for_of_async_evaluation_test PRIVATE ABCD_TEST_FOR_OF_EVALUATION=1 ABCD_TEST_FOR_OF_ASYNC=1)
  target_link_libraries(for_of_async_evaluation_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_async_evaluation_test PRIVATE tests/support)
  function(add_async_iteration_profile suffix input entity)
    add_test(NAME for_of_async_evaluation${suffix}_test COMMAND for_of_async_evaluation_test "${input}" ${entity})
    add_test(NAME for_of_async_scale${suffix}_test COMMAND for_of_async_evaluation_test "${input}" ${entity} --scale)
    add_test(NAME for_of_async_variants${suffix}_test COMMAND for_of_async_evaluation_test "${input}" ${entity} --variants)
  endfunction()
  set(async_iteration_dir "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_composition")
  add_async_iteration_profile("" "${async_iteration_dir}/async.abc" 392)
  add_async_iteration_profile("_o1" "${async_iteration_dir}/async.O1.abc" 395)
  add_executable(for_of_iteration_test tests/unit/source/for_of_iteration_test.cc)
  target_link_libraries(for_of_iteration_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_iteration_test PRIVATE tests/support)
  function(add_for_of_profile suffix subdir acquisition_pc)
    add_test(NAME iterator_acquisition_inventory${suffix}_test COMMAND close_completion_probe
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc" --acquisitions)
    set_tests_properties(iterator_acquisition_inventory${suffix}_test PROPERTIES
      PASS_REGULAR_EXPRESSION "acquisition method=387 record=.*pc=${acquisition_pc}")
    add_test(NAME for_of_pipeline_probe${suffix}_test COMMAND close_completion_probe
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc" 387 --evaluation)
    set_tests_properties(for_of_pipeline_probe${suffix}_test PROPERTIES
      PASS_REGULAR_EXPRESSION "evaluation-verified")
    add_test(NAME for_of_selection${suffix}_test COMMAND for_of_selection_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_selection/${subdir}main.abc" 395)
    add_test(NAME for_of_selection_scale${suffix}_test COMMAND for_of_selection_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_selection/${subdir}main.abc" 395 --scale)
    add_test(NAME for_of_selection_variants${suffix}_test COMMAND for_of_selection_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_selection/${subdir}main.abc" 395 --variants)
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME for_of_selection_cli${suffix}_test COMMAND "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_selection.mjs" $<TARGET_FILE:abc_structure>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_selection/${subdir}main.abc"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_selection/main.js")
    endif()
    add_test(NAME for_of_forwarding${suffix}_test COMMAND for_of_draft_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_forwarding/${subdir}main.abc" 391)
    add_test(NAME for_of_forwarding_scale${suffix}_test COMMAND for_of_draft_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_forwarding/${subdir}main.abc" 391 --scale)
    add_test(NAME for_of_forwarding_variants${suffix}_test COMMAND for_of_draft_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_forwarding/${subdir}main.abc" 391 --variants)
    if(ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME for_of_forwarding_cli${suffix}_test COMMAND "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_forwarding.mjs" $<TARGET_FILE:abc_structure> $<TARGET_FILE:for_of_draft_test>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_forwarding/${subdir}main.abc"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_forwarding/main.js"
        "${ABCD_SDK_COMPILER}")
    endif()
    add_test(NAME for_of_draft_fixture${suffix}_test COMMAND for_of_draft_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc" 387)
    add_test(NAME for_of_draft_scale${suffix}_test COMMAND for_of_draft_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc" 387 --scale)
    add_test(NAME for_of_draft_variants${suffix}_test COMMAND for_of_draft_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc" 387 --variants)
    if(ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME for_of_source_cli${suffix}_test COMMAND "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_source.mjs" $<TARGET_FILE:abc_structure> $<TARGET_FILE:for_of_draft_test>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/main.js"
        "${ABCD_SDK_COMPILER}")
    endif()
    add_test(NAME for_of_draft_exits_close${suffix}_test COMMAND close_completion_probe
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}exits.abc" 408 --control)
    set_tests_properties(for_of_draft_exits_close${suffix}_test PROPERTIES
      PASS_REGULAR_EXPRESSION "protocol-control units=")
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME for_of_draft_source${suffix}_test COMMAND ${ABCD_NODE_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_draft.mjs" $<TARGET_FILE:for_of_draft_test>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/${subdir}main.abc"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_draft/main.js")
    endif()
    add_test(NAME for_of_iteration_liveout${suffix}_test COMMAND for_of_iteration_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_iteration/${subdir}main.abc" 391)
  endfunction()
  add_for_of_profile("" "" 32)
  add_for_of_profile("_o1" "O1/" 18)
  add_executable(for_of_identity_test tests/unit/source/for_of_identity_test.cc)
  target_link_libraries(for_of_identity_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_of_identity_test PRIVATE tests/support)
  add_executable(protocol_topology_test tests/unit/source/protocol_topology_test.cc)
  target_link_libraries(protocol_topology_test PRIVATE abcd_source abcd_json)
  target_include_directories(protocol_topology_test PRIVATE tests/support)
  add_abc_profiles(protocol_enclosure protocol_topology_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple/catch@ABC_SUFFIX@.abc" 416)
  add_executable(close_completion_test tests/unit/source/close_completion_test.cc)
  target_link_libraries(close_completion_test PRIVATE abcd_source abcd_json)
  target_include_directories(close_completion_test PRIVATE tests/support)
  add_test(NAME close_completion_o1_test COMMAND close_completion_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/O1/main.abc" --o1)
  add_test(NAME close_completion_test COMMAND close_completion_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/main.abc")
  add_test(NAME close_entries_nested_test COMMAND close_entries_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/main.abc" 395)
  add_test(NAME close_entries_nested_o1_test COMMAND close_entries_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/O1/main.abc" 395 --o1)
  add_test(NAME close_entries_nested_fixture_test COMMAND close_entries_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_nested/main.abc" 396)
  add_test(NAME close_entries_nested_fixture_o1_test COMMAND close_entries_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_nested/O1/main.abc" 396 --o1)
  add_executable(close_entries_test tests/unit/source/close_entries_test.cc)
  target_link_libraries(close_entries_test PRIVATE abcd_source abcd_json)
  target_include_directories(close_entries_test PRIVATE tests/support)
  add_test(NAME close_entries_o1_test COMMAND close_entries_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/O1/main.abc" --o1)
  add_test(NAME close_entries_test COMMAND close_entries_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/main.abc")
  target_link_libraries(completion_relation_abc_test PRIVATE abcd_analysis)
  add_test(NAME completion_relation_abc_test COMMAND completion_relation_abc_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/main.abc")
  add_test(NAME completion_relation_abc_o1_test COMMAND completion_relation_abc_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol/O1/main.abc" --o1)
  add_executable(completion_relation_test tests/unit/analysis/completion_relation_test.cc)
  target_link_libraries(completion_relation_test PRIVATE abcd_analysis)
  add_test(NAME completion_relation_test COMMAND completion_relation_test)
  add_executable(raw_event_graph_test tests/unit/analysis/raw_event_graph_test.cc)
  target_link_libraries(raw_event_graph_test PRIVATE abcd_analysis)
  add_test(NAME raw_event_graph_test COMMAND raw_event_graph_test)
  add_executable(await_catch_flow_test tests/unit/analysis/await_catch_flow_test.cc)
  target_link_libraries(await_catch_flow_test PRIVATE abcd_analysis)
  add_test(NAME await_catch_flow_test COMMAND await_catch_flow_test)
  add_executable(control_composition_test tests/unit/source/control_composition_test.cc)
  target_link_libraries(control_composition_test PRIVATE abcd_source)
  target_include_directories(control_composition_test PRIVATE tests/support)
  add_test(NAME control_composition_test COMMAND control_composition_test)
  add_executable(loop_exit_test tests/unit/source/loop_exit_test.cc)
  target_link_libraries(loop_exit_test PRIVATE abcd_source)
  target_include_directories(loop_exit_test PRIVATE tests/support)
  add_test(NAME loop_exit_test COMMAND loop_exit_test)
  add_executable(exception_copies_test tests/unit/source/exception_copies_test.cc)
  target_link_libraries(exception_copies_test PRIVATE abcd_source)
  target_include_directories(exception_copies_test PRIVATE tests/support)
  add_test(NAME exception_copies_test COMMAND exception_copies_test)
  add_test(NAME equivalent_catch_phi_test COMMAND exception_copies_test --equivalent-catch-phi)
  add_test(NAME tree_edge_scratch_test COMMAND exception_copies_test --edge-scratch)
  add_test(NAME iterator_private_alias_test COMMAND exception_copies_test --private-iterator-alias)
  add_test(NAME loop_step_snapshot_copy_test COMMAND exception_copies_test --loop-step-snapshot)
  add_executable(exception_result_stages_test tests/unit/source/exception_result_stages_test.cc)
  target_link_libraries(exception_result_stages_test PRIVATE abcd_source)
  target_include_directories(exception_result_stages_test PRIVATE tests/support)
  add_test(NAME exception_result_stages_test COMMAND exception_result_stages_test)
  add_executable(exception_result_recovery_test tests/unit/source/exception_result_recovery_test.cc)
  target_link_libraries(exception_result_recovery_test PRIVATE abcd_source)
  target_include_directories(exception_result_recovery_test PRIVATE tests/support)
  add_test(NAME exception_result_recovery_test COMMAND exception_result_recovery_test)
  add_executable(tree_constants_test tests/unit/source/tree_constants_test.cc)
  target_link_libraries(tree_constants_test PRIVATE abcd_source)
  add_test(NAME tree_constants_test COMMAND tree_constants_test)
  add_executable(class_tree_context_test tests/unit/source/class_tree_context_test.cc tools/tree_position_json.cc)
  add_executable(suspension_operands_test tests/unit/source/suspension_operands_test.cc)
  target_include_directories(suspension_operands_test PRIVATE tests/support)
  target_link_libraries(suspension_operands_test PRIVATE abcd_source)
  add_test(NAME suspension_operands_test COMMAND suspension_operands_test)
  add_executable(predicate_partition_test tests/unit/source/predicate_partition_test.cc)
  target_include_directories(predicate_partition_test PRIVATE tests/support)
  target_link_libraries(predicate_partition_test PRIVATE abcd_source abcd_json)
  add_test(NAME predicate_partition_test COMMAND predicate_partition_test)
  add_executable(phase_reference_test tests/unit/source/phase_reference_test.cc)
  target_include_directories(phase_reference_test PRIVATE tests/support)
  target_link_libraries(phase_reference_test PRIVATE abcd_source)
  add_test(NAME phase_reference_test COMMAND phase_reference_test)
  add_test(NAME phase_rollback_scale_test COMMAND phase_reference_test --rollback-scale)
  add_test(NAME catch_snapshot_reference_test COMMAND phase_reference_test --catch-snapshots)
  add_test(NAME cell_postfix_reference_test COMMAND phase_reference_test --cell-postfix)
  add_executable(decision_literal_test tests/unit/source/decision_literal_test.cc)
  target_link_libraries(decision_literal_test PRIVATE abcd_source)
  add_test(NAME decision_literal_test COMMAND decision_literal_test)
  add_executable(member_update_test tests/unit/source/member_update_test.cc)
  target_include_directories(member_update_test PRIVATE tests/support)
  target_link_libraries(member_update_test PRIVATE abcd_source)
  add_test(NAME member_update_test COMMAND member_update_test)
  add_executable(constructor_event_view_test tests/unit/source/constructor_event_view_test.cc)
  target_include_directories(constructor_event_view_test PRIVATE tests/support)
  target_link_libraries(constructor_event_view_test PRIVATE abcd_source)
  add_test(NAME constructor_event_view_test COMMAND constructor_event_view_test)
  add_executable(capture_completed_store_cycle_test tests/unit/source/capture_completed_store_cycle_test.cc)
  target_link_libraries(capture_completed_store_cycle_test PRIVATE abcd_source)
  target_include_directories(capture_completed_store_cycle_test PRIVATE tests/support)
  add_test(NAME capture_completed_store_cycle_test COMMAND capture_completed_store_cycle_test)
  add_executable(literal_field_forest_test tests/unit/source/literal_field_forest_test.cc)
  target_link_libraries(literal_field_forest_test PRIVATE abcd_source)
  target_include_directories(literal_field_forest_test PRIVATE tests/support)
  add_test(NAME literal_field_forest_test COMMAND literal_field_forest_test)
  add_executable(nested_literal_arm_test tests/unit/source/nested_literal_arm_test.cc)
  target_include_directories(nested_literal_arm_test PRIVATE tests/support)
  target_link_libraries(nested_literal_arm_test PRIVATE abcd_source)
  add_test(NAME nested_literal_arm_test COMMAND nested_literal_arm_test)
  add_test(NAME retained_literal_arm_test COMMAND nested_literal_arm_test --retained)
  add_executable(result_saved_composition_test tests/unit/source/result_saved_composition_test.cc)
  target_include_directories(result_saved_composition_test PRIVATE tests/support)
  target_link_libraries(result_saved_composition_test PRIVATE abcd_source)
  add_test(NAME result_saved_composition_test COMMAND result_saved_composition_test)
  add_executable(phase_snapshot_reads_test tests/unit/source/phase_snapshot_reads_test.cc)
  target_include_directories(phase_snapshot_reads_test PRIVATE tests/support)
  target_link_libraries(phase_snapshot_reads_test PRIVATE abcd_source)
  add_test(NAME phase_snapshot_reads_test COMMAND phase_snapshot_reads_test)
  add_executable(phase_composition_test tests/unit/source/phase_composition_test.cc)
  target_include_directories(phase_composition_test PRIVATE tests/support)
  target_link_libraries(phase_composition_test PRIVATE abcd_source)
  add_test(NAME phase_composition_test COMMAND phase_composition_test)
  add_test(NAME phase_catch_anchor_test COMMAND phase_composition_test --catch-anchor)
  add_test(NAME later_eager_operand_test COMMAND phase_composition_test --later-eager)
  add_test(NAME nested_receiver_replay_test COMMAND phase_composition_test --nested-receiver-replay)
  add_executable(joint_selection_call_test tests/integration/joint_selection_call.cc)
  target_include_directories(joint_selection_call_test PRIVATE tests/support)
  target_link_libraries(joint_selection_call_test PRIVATE abcd_source)
  add_test(NAME joint_selection_call_test COMMAND joint_selection_call_test)
  target_link_libraries(class_tree_context_test PRIVATE abcd_source abcd_json)
  add_test(NAME class_tree_context_test COMMAND class_tree_context_test)
  add_test(NAME catch_payload_loop_source_test COMMAND class_tree_context_test --catch-payload-loop)
  add_test(NAME hosted_iterator_source_test COMMAND class_tree_context_test --hosted-iterator)
  add_test(NAME hosted_receiver_call_source_test COMMAND class_tree_context_test --hosted-call)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME catch_payload_loop_behavior_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/catch_payload_loop.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME hosted_iterator_behavior_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/hosted_iterator.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME hosted_receiver_call_behavior_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/hosted_receiver_call.mjs $<TARGET_FILE:class_tree_context_test>)
  endif()
  add_executable(module_completion_positions_test tests/unit/source/module_completion_positions_test.cc tools/tree_position_json.cc)
  target_link_libraries(module_completion_positions_test PRIVATE abcd_source abcd_json)
  add_test(NAME module_completion_positions_test COMMAND module_completion_positions_test)
  add_executable(optional_access_test tests/unit/source/optional_access_test.cc tools/tree_position_json.cc)
  target_link_libraries(optional_access_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_access_test COMMAND optional_access_test --plan)
  add_executable(optional_member_spine_test tests/unit/source/optional_member_spine_test.cc tools/tree_position_json.cc)
  target_link_libraries(optional_member_spine_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_member_spine_test COMMAND optional_member_spine_test)
  add_executable(optional_postfix_test tests/unit/source/optional_postfix_test.cc)
  target_link_libraries(optional_postfix_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_postfix_test COMMAND optional_postfix_test)
  add_executable(optional_postfix_decode_test tests/integration/optional_postfix_decode.cc)
  target_link_libraries(optional_postfix_decode_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_postfix_decode_test COMMAND optional_postfix_decode_test)
  add_executable(optional_statement_test tests/unit/source/optional_statement_test.cc tools/tree_position_json.cc)
  target_link_libraries(optional_statement_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_statement_test COMMAND optional_statement_test)
  add_executable(optional_continuation_test tests/unit/source/optional_continuation_test.cc)
  target_link_libraries(optional_continuation_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_continuation_test COMMAND optional_continuation_test)
  add_executable(exception_demand_test tests/unit/source/exception_demand_test.cc)
  target_link_libraries(exception_demand_test PRIVATE abcd_source)
  add_test(NAME exception_demand_test COMMAND exception_demand_test)
  add_executable(optional_composition_test tests/unit/source/optional_composition_test.cc)
  target_link_libraries(optional_composition_test PRIVATE abcd_source abcd_json)
  add_test(NAME optional_composition_test COMMAND optional_composition_test)
  add_executable(nullish_fallback_test tests/unit/source/nullish_fallback_test.cc tools/tree_position_json.cc)
  target_link_libraries(nullish_fallback_test PRIVATE abcd_source abcd_json)
  add_test(NAME nullish_fallback_test COMMAND nullish_fallback_test)
  add_executable(phase_copy_test tests/unit/source/phase_copy_test.cc)
  target_link_libraries(phase_copy_test PRIVATE abcd_source abcd_json)
  add_test(NAME phase_copy_test COMMAND phase_copy_test)
  add_executable(loop_syntax_test tests/unit/source/loop_syntax_test.cc)
  target_link_libraries(loop_syntax_test PRIVATE abcd_source abcd_json)
  add_test(NAME loop_syntax_test COMMAND loop_syntax_test)
  add_executable(loop_transition_test tests/unit/source/loop_transition_test.cc)
  target_link_libraries(loop_transition_test PRIVATE abcd_source abcd_json)
  add_test(NAME loop_transition_test COMMAND loop_transition_test)
  add_executable(loop_initializer_test tests/unit/source/loop_initializer_test.cc)
  target_link_libraries(loop_initializer_test PRIVATE abcd_source abcd_json)
  add_source_fixture(loop_initializer_test 32000000 60000 --emit)
  add_executable(binding_initializer_test tests/unit/source/binding_initializer_test.cc
    tests/unit/source/entry_initializer_checks.cc tests/unit/source/expression_initializer_checks.cc)
  target_link_libraries(binding_initializer_test PRIVATE abcd_source abcd_json)
  add_source_fixture(binding_initializer_test 32000000 0 --emit)
  add_executable(declaration_value_test tests/unit/source/declaration_value_test.cc)
  target_link_libraries(declaration_value_test PRIVATE abcd_source abcd_json)
  add_source_fixture(declaration_value_test 32000000 0 --emit)
  add_executable(binding_interference_test tests/unit/source/binding_interference_test.cc)
  target_link_libraries(binding_interference_test PRIVATE abcd_source abcd_json)
  add_source_fixture(binding_interference_test 16777216 60000 --emit)
  # The producer owns two fixed workers; account for both in CTest's -j budget.
  set_tests_properties(binding_interference_test PROPERTIES PROCESSORS 2)
  add_executable(flow_units_test tests/unit/source/flow_units_test.cc)
  target_link_libraries(flow_units_test PRIVATE abcd_source)
  add_test(NAME flow_units_test COMMAND flow_units_test)
  add_executable(recovery_flow_test tests/unit/source/recovery_flow_test.cc)
  target_link_libraries(recovery_flow_test PRIVATE abcd_source)
  add_test(NAME recovery_flow_test COMMAND recovery_flow_test)
  add_executable(statement_snapshot_test tests/unit/source/statement_snapshot_test.cc)
  target_link_libraries(statement_snapshot_test PRIVATE abcd_source abcd_json)
  add_source_fixture(statement_snapshot_test 32000000 0 --emit)
  add_executable(definition_elision_test tests/unit/source/definition_elision_test.cc)
  target_link_libraries(definition_elision_test PRIVATE abcd_source abcd_json)
  add_source_fixture(definition_elision_test 16000000 0 --emit)
  add_executable(stored_result_test tests/unit/source/stored_result_test.cc)
  target_link_libraries(stored_result_test PRIVATE abcd_source abcd_json)
  add_source_fixture(stored_result_test 32000000 0 --emit)
  add_executable(local_initializer_test tests/unit/source/local_initializer_test.cc)
  target_link_libraries(local_initializer_test PRIVATE abcd_source abcd_json)
  add_source_fixture(local_initializer_test 16000000 0 --emit)
  add_executable(snapshot_syntax_test tests/unit/source/snapshot_syntax_test.cc tools/tree_position_json.cc)
  target_link_libraries(snapshot_syntax_test PRIVATE abcd_source abcd_json)
  add_test(NAME snapshot_syntax_test COMMAND snapshot_syntax_test)
  add_executable(snapshot_optional_test tests/unit/source/snapshot_optional_test.cc)
  target_link_libraries(snapshot_optional_test PRIVATE abcd_source abcd_json)
  add_source_fixture(snapshot_optional_test 16777216 0)
  add_executable(nullish_selection_test tests/unit/source/nullish_selection_test.cc)
  target_link_libraries(nullish_selection_test PRIVATE abcd_source abcd_json)
  add_source_fixture(nullish_selection_test 16777216 0)
  add_executable(module_family_print_test tests/unit/source/module_family_print_test.cc)
  target_link_libraries(module_family_print_test PRIVATE abcd_source abcd_json)
  add_test(NAME module_family_print_test COMMAND module_family_print_test)
  add_executable(selection_consumer_test tests/unit/source/selection_consumer_test.cc)
  target_link_libraries(selection_consumer_test PRIVATE abcd_source abcd_json)
  add_test(NAME selection_consumer_test COMMAND selection_consumer_test)
  add_executable(evaluation_input_test tests/unit/source/evaluation_input_test.cc)
  target_link_libraries(evaluation_input_test PRIVATE abcd_source abcd_json)
  add_test(NAME evaluation_input_test COMMAND evaluation_input_test)

  add_executable(selection_sequence_coverage_test tests/unit/source/selection_sequence_coverage_test.cc)
  target_link_libraries(selection_sequence_coverage_test PRIVATE abcd_source)
  add_test(NAME selection_sequence_coverage_test COMMAND selection_sequence_coverage_test)
  add_test(NAME selection_suffix_coverage_test COMMAND selection_sequence_coverage_test --suffix)
  add_test(NAME selection_discarded_arm_test COMMAND selection_sequence_coverage_test --discarded-arm)
  add_executable(logical_coverage_test tests/unit/source/logical_coverage_test.cc)
  target_link_libraries(logical_coverage_test PRIVATE abcd_source abcd_json)
  add_test(NAME logical_coverage_test COMMAND logical_coverage_test)
  add_executable(phi_literal_evaluation_test tests/unit/source/phi_literal_evaluation_test.cc)
  target_include_directories(phi_literal_evaluation_test PRIVATE tests/support)
  target_link_libraries(phi_literal_evaluation_test PRIVATE abcd_source)
  add_test(NAME phi_literal_evaluation_test COMMAND phi_literal_evaluation_test)
  add_executable(reference_arguments_test tests/unit/source/reference_arguments_test.cc)
  target_link_libraries(reference_arguments_test PRIVATE abcd_source)
  add_test(NAME reference_arguments_test COMMAND reference_arguments_test)
  add_executable(local_joint_domains_test tests/integration/local_joint_domains.cc)
  target_link_libraries(local_joint_domains_test PRIVATE abcd_source)
  foreach(profile default o0 o1 api12-default api12-o0 api12-o1)
    add_test(NAME local_joint_domains_${profile}_test COMMAND local_joint_domains_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/local_joint_constructions/calls-${profile}.abc)
  endforeach()
  add_executable(joint_selection_use_test tests/unit/source/joint_selection_use_test.cc)
  target_link_libraries(joint_selection_use_test PRIVATE abcd_source)
  add_test(NAME joint_selection_use_test COMMAND joint_selection_use_test)
  add_executable(logical_reference_routes_test tests/unit/source/logical_reference_routes_test.cc)
  target_include_directories(logical_reference_routes_test PRIVATE tests/support)
  target_link_libraries(logical_reference_routes_test PRIVATE abcd_source)
  add_test(NAME logical_reference_routes_test COMMAND logical_reference_routes_test)
  add_executable(retained_call_selection_test tests/unit/source/retained_call_selection_test.cc)
  target_link_libraries(retained_call_selection_test PRIVATE abcd_source)
  add_test(NAME retained_call_selection_test COMMAND retained_call_selection_test)
  add_executable(logical_regions_test tests/unit/source/logical_regions_test.cc)
  target_link_libraries(logical_regions_test PRIVATE abcd_source abcd_json)
  add_test(NAME logical_regions_test COMMAND logical_regions_test)
  add_test(NAME selection_memory_lifetime_test COMMAND logical_regions_test --selection-lifetime)
  add_test(NAME literal_arm_view_test COMMAND logical_regions_test --literal-arm)
  add_executable(snapshot_candidate_test tests/unit/source/snapshot_candidate_test.cc)
  target_link_libraries(snapshot_candidate_test PRIVATE abcd_source abcd_json)
  add_test(NAME snapshot_candidate_test COMMAND snapshot_candidate_test)
  add_executable(eager_snapshot_test tests/unit/source/eager_snapshot_test.cc)
  target_link_libraries(eager_snapshot_test PRIVATE abcd_source)
  add_test(NAME eager_snapshot_test COMMAND eager_snapshot_test)
  add_test(NAME eager_snapshot_restore_prefix_test COMMAND eager_snapshot_test --restore-prefix)
  add_executable(logical_tree_test tests/unit/source/logical_tree_test.cc)
  target_link_libraries(logical_tree_test PRIVATE abcd_source)
  add_test(NAME logical_tree_test COMMAND logical_tree_test)
  add_executable(tree_structure_test tests/unit/source/tree_structure_test.cc)
  target_link_libraries(tree_structure_test PRIVATE abcd_source)
  add_test(NAME tree_structure_test COMMAND tree_structure_test)
  foreach(optimization O0 O1 O2)
    add_test(NAME named_tdz_constants_${optimization}_test COMMAND tree_structure_test --named-tdz-constants
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/environment_renewal/late-capture-${optimization}.abc)
  endforeach()
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME named_tdz_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/named_tdz.mjs $<TARGET_FILE:tree_structure_test>)
  endif()
  if(ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
    add_test(NAME definite_tdz_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/definite_tdz.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/definite_tdz/source.js)
    add_test(NAME environment_renewal_arkts_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/environment_renewal_arkts.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      "${ABCD_SDK_DISASM}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/environment_renewal/late-capture.js)
    add_test(NAME checked_reference_root_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_reference_root.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/checked_reference_root/source.js
      ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME composed_snapshots_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/composed_snapshots.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/composed_snapshots/source.js)
    add_test(NAME deferred_capture_updates_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/deferred_capture_updates.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/deferred_capture_updates/source.js)
  endif()
  add_executable(carried_slot_test tests/unit/source/carried_slot_test.cc)
  target_link_libraries(carried_slot_test PRIVATE abcd_source)
  add_test(NAME carried_slot_test COMMAND carried_slot_test)
  foreach(optimization O0 O1 O2)
    add_test(NAME carried_slot_writable_${optimization}_test COMMAND carried_slot_test --writable-abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/environment_renewal/writable-capture-${optimization}.abc)
  endforeach()
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME carried_slot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/carried_slot.mjs $<TARGET_FILE:carried_slot_test>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/environment_renewal_carry.mjs)
  endif()
  add_executable(try_tree_test tests/unit/source/try_tree_test.cc)
  target_link_libraries(try_tree_test PRIVATE abcd_source)
  add_test(NAME try_tree_test COMMAND try_tree_test)
  add_executable(coroutine_try_index_test tests/unit/source/coroutine_try_index_test.cc)
  target_link_libraries(coroutine_try_index_test PRIVATE abcd_source)
  add_test(NAME coroutine_try_index_test COMMAND coroutine_try_index_test)
  add_executable(family_enclosure_test tests/unit/source/family_enclosure_test.cc)
  target_link_libraries(family_enclosure_test PRIVATE abcd_source)
  add_test(NAME family_enclosure_test COMMAND family_enclosure_test)
  add_executable(lexical_stores_test tests/unit/source/lexical_stores_test.cc)
  target_link_libraries(lexical_stores_test PRIVATE abcd_source)
  target_include_directories(lexical_stores_test PRIVATE tests/support)
  add_test(NAME lexical_stores_test COMMAND lexical_stores_test)
  add_executable(family_route_failure_test tests/unit/source/family_route_failure_test.cc)
  target_link_libraries(family_route_failure_test PRIVATE abcd_source)
  add_test(NAME family_route_failure_test COMMAND family_route_failure_test)
  add_executable(original_completion_test tests/unit/source/original_completion_test.cc)
  target_link_libraries(original_completion_test PRIVATE abcd_source abcd_json)
  add_source_fixture(original_completion_test 16000000 120000 --source)
  add_executable(function_tree_test tests/unit/source/function_tree_test.cc)
  add_executable(partial_tree_test tests/unit/source/partial_tree_test.cc)
  target_link_libraries(partial_tree_test PRIVATE abcd_source)
  add_test(NAME partial_tree_test COMMAND partial_tree_test)
  add_executable(partial_build_test tests/unit/source/partial_build_test.cc)
  target_include_directories(partial_build_test PRIVATE tests/support)
  target_link_libraries(partial_build_test PRIVATE abcd_source)
  add_test(NAME partial_build_test COMMAND partial_build_test)
  add_executable(partial_file_test tests/unit/source/partial_file_test.cc
    tools/family_value_inspect.cc tools/tree_position_json.cc)
  target_include_directories(partial_file_test PRIVATE tests/support)
  target_link_libraries(partial_file_test PRIVATE abcd_source abcd_json)
  add_test(NAME partial_file_test COMMAND partial_file_test)
  add_executable(loop_closure_file_test tests/unit/source/loop_closure_file_test.cc
    tools/family_value_inspect.cc tools/tree_position_json.cc)
  target_include_directories(loop_closure_file_test PRIVATE tests/support)
  target_link_libraries(loop_closure_file_test PRIVATE abcd_source abcd_json)
  add_test(NAME loop_closure_file_test COMMAND loop_closure_file_test)
  add_executable(control_view_test tests/unit/source/control_view_test.cc)
  target_link_libraries(control_view_test PRIVATE abcd_source)
  add_test(NAME control_view_test COMMAND control_view_test)
  target_link_libraries(function_tree_test PRIVATE abcd_source abcd_json)
  add_test(NAME function_tree_test COMMAND function_tree_test)
  add_executable(aggregate_flow_test tests/unit/source/aggregate_flow_test.cc)
  target_link_libraries(aggregate_flow_test PRIVATE abcd_source abcd_json)
  add_source_fixture(aggregate_flow_test 16000000 120000 --emit)
  add_executable(snapshot_flow_test tests/unit/source/snapshot_flow_test.cc)
  target_link_libraries(snapshot_flow_test PRIVATE abcd_source)
  add_test(NAME snapshot_flow_test COMMAND snapshot_flow_test)
  add_executable(property_flow_test tests/unit/source/property_flow_test.cc)
  target_link_libraries(property_flow_test PRIVATE abcd_source abcd_json)
  add_test(NAME property_flow_test COMMAND property_flow_test)
  add_executable(recovery_projection_test tests/unit/source/recovery_projection_test.cc)
  target_link_libraries(recovery_projection_test PRIVATE abcd_source abcd_json)
  add_test(NAME recovery_projection_test COMMAND recovery_projection_test)
  add_executable(binding_plan_test tests/unit/source/binding_plan_test.cc)
  target_link_libraries(binding_plan_test PRIVATE abcd_source)
  add_test(NAME binding_plan_test COMMAND binding_plan_test)
  add_executable(parameter_plan_test tests/unit/source/parameter_plan_test.cc)
  target_link_libraries(parameter_plan_test PRIVATE abcd_source)
  add_test(NAME parameter_plan_test COMMAND parameter_plan_test)
  add_executable(class_self_initialization_test tests/unit/source/class_self_initialization_test.cc tests/unit/source/class_self_enclosure_checks.cc tools/record_failure_json.cc)
  target_include_directories(class_self_initialization_test PRIVATE tests/support)
  target_link_libraries(class_self_initialization_test PRIVATE abcd_source abcd_json)
  set(class_self_inputs "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_self_initialization")
  foreach(class_self_level IN ITEMS O0 O1)
    set(test_suffix "")
    set(input_suffix "")
    if(class_self_level STREQUAL "O1")
      set(test_suffix "_o1")
      set(input_suffix "-O1")
    endif()
    add_test(NAME class_self_initialization${test_suffix}_test COMMAND class_self_initialization_test
      "${class_self_inputs}/self${input_suffix}.abc")
    foreach(class_self_case outer throwing reentry branches copies accessors constructor_throw completed completed_throw member_nested member_throwing initializer_nested)
      add_test(NAME class_self_initialization_${class_self_case}${test_suffix}_test COMMAND class_self_initialization_test
        "${class_self_inputs}/${class_self_case}${input_suffix}.abc")
    endforeach()
    # The synthetic enclosure lacks module-load projection. class_completed_source_test checks the exporter.
    add_test(NAME class_self_initialization_completed_self${test_suffix}_test COMMAND class_self_initialization_test
      "${class_self_inputs}/completed_self${input_suffix}.abc" --certificate-only)
    add_test(NAME class_self_outer_tdz${test_suffix}_test COMMAND class_self_initialization_test
      "${class_self_inputs}/outer_tdz${input_suffix}.abc" --tdz-gate)
  endforeach()
  if(ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE)
    add_executable(class_completed_source_test tests/integration/class_completed_test.cc)
    target_link_libraries(class_completed_source_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(class_completed_source_test abc_structure)
    add_test(NAME class_completed_source_test COMMAND class_completed_source_test
      $<TARGET_FILE:abc_structure> "${class_self_inputs}"
      "${CMAKE_CURRENT_BINARY_DIR}/class-completed" "${ABCD_NODE_EXECUTABLE}")
  endif()
  if(EXISTS "${ABCD_SDK_COMPILER}")
    if(ABCD_BUILD_TOOLS)
      if(ABCD_NODE_EXECUTABLE)
        add_test(NAME class_self_async_members_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_self_async_members.mjs $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_self_initialization/async_members.js)
        add_test(NAME class_self_phased_outer_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_self_phased_outer.mjs $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_self_initialization/phased_outer.js)
        add_test(NAME class_static_try_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_static_try.mjs $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
      endif()
      add_test(NAME class_self_consumption_source_test COMMAND ${Python3_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_self_consumption.py"
        $<TARGET_FILE:abc_structure>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_self_initialization"
        "${CMAKE_CURRENT_BINARY_DIR}/class-self-consumption"
        "${ABCD_SDK_COMPILER}")
    endif()
  endif()
  if(ABCD_BUILD_TOOLS)
    add_library(sdk_roundtrip_support STATIC tests/integration/sdk_roundtrip.cc)
    target_link_libraries(sdk_roundtrip_support PUBLIC isa_event_correspondence)
    add_executable(class_self_ports_roundtrip_test tests/integration/class_self_ports_roundtrip_test.cc)
    target_link_libraries(class_self_ports_roundtrip_test PRIVATE sdk_roundtrip_support)
    add_dependencies(class_self_ports_roundtrip_test abc_structure class_self_initialization_test)
    add_test(NAME class_self_ports_roundtrip_source_test COMMAND class_self_ports_roundtrip_test
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:class_self_initialization_test>
      "${class_self_inputs}" "${CMAKE_CURRENT_BINARY_DIR}/class-self-ports-roundtrip"
      "${script_compiler}" "${script_disassembler}")
    set_tests_properties(class_self_ports_roundtrip_source_test PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  if(EXISTS "${ABCD_ES2ABC}" OR TARGET wsl_es2abc)
    add_executable(class_self_initialization_scale_test tests/integration/class_self_initialization_scale_test.cc)
    target_link_libraries(class_self_initialization_scale_test PRIVATE cli_test_fixture)
    add_dependencies(class_self_initialization_scale_test class_self_initialization_test)
    if(TARGET wsl_es2abc)
      add_dependencies(class_self_initialization_scale_test wsl_es2abc)
    endif()
    add_test(NAME class_self_initialization_scale_test COMMAND class_self_initialization_scale_test
      $<TARGET_FILE:class_self_initialization_test> "${ABCD_ES2ABC}")
  endif()
  add_executable(environment_cleanup_test tests/unit/source/environment_cleanup_test.cc tools/tree_position_json.cc)
  target_include_directories(environment_cleanup_test PRIVATE tests/support)
  target_link_libraries(environment_cleanup_test PRIVATE abcd_source abcd_json)
  add_test(NAME environment_cleanup_test COMMAND environment_cleanup_test)
  add_test(NAME class_self_data_buffer_test COMMAND environment_cleanup_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/static_data_initializer/source-default.abc" 525 buffer)
  add_test(NAME class_self_data_buffer_o1_test COMMAND environment_cleanup_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/static_data_initializer/source-O1.abc" 525 buffer)
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc")
    add_test(NAME environment_cleanup_entry_test COMMAND environment_cleanup_test
      "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" 12208)
  endif()
  add_executable(cell_parameter_default_test tests/unit/source/cell_parameter_default_test.cc tools/record_failure_json.cc)
  target_link_libraries(cell_parameter_default_test PRIVATE abcd_source abcd_json)
  add_test(NAME cell_parameter_default_test COMMAND cell_parameter_default_test)
  add_executable(string_defaults_test tests/unit/source/string_defaults_test.cc)
  target_link_libraries(string_defaults_test PRIVATE abcd_source)
  add_test(NAME string_defaults_test COMMAND string_defaults_test)
  add_executable(default_candidates_test tests/unit/source/default_candidates_test.cc)
  target_link_libraries(default_candidates_test PRIVATE abcd_source)
  add_test(NAME default_candidates_test COMMAND default_candidates_test)
  add_executable(parameter_expression_test tests/unit/source/parameter_expression_test.cc)
  target_link_libraries(parameter_expression_test PRIVATE abcd_source)
  add_test(NAME parameter_expression_test COMMAND parameter_expression_test)
  if(ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE)
    if(EXISTS "${script_compiler}")
      add_executable(script_runtime_test tests/integration/script_runtime_test.cc)
      target_link_libraries(script_runtime_test PRIVATE cli_test_fixture abcd_json)
      add_dependencies(script_runtime_test abc_structure)
      add_test(NAME script_construct_spread_source_test COMMAND script_runtime_test spread
        $<TARGET_FILE:abc_structure> "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_BINARY_DIR}/script-construct-spread" "${script_compiler}")
      add_test(NAME script_entry_receiver_source_test COMMAND script_runtime_test receiver
        $<TARGET_FILE:abc_structure> "${ABCD_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_BINARY_DIR}/script-entry-receiver" "${script_compiler}")
      if(EXISTS "${script_disassembler}")
        add_executable(class_initializer_composition_test tests/integration/class_initializer_composition_test.cc)
        target_link_libraries(class_initializer_composition_test PRIVATE isa_event_correspondence)
        add_dependencies(class_initializer_composition_test abc_structure isa_coverage_probe)
        set(initializer_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_initializer_composition")
        add_test(NAME class_initializer_composition_source_test COMMAND class_initializer_composition_test
          $<TARGET_FILE:abc_structure> "${initializer_fixtures}"
          "${CMAKE_CURRENT_BINARY_DIR}/class-initializer-composition"
          "${script_compiler}" "${script_disassembler}" "${ABCD_NODE_EXECUTABLE}")
        add_test(NAME class_initializer_independent_owners_source_test COMMAND class_initializer_composition_test
          $<TARGET_FILE:abc_structure> "${initializer_fixtures}/mixed_owners.js"
          "${CMAKE_CURRENT_BINARY_DIR}/class-initializer-independent-owners"
          "${script_compiler}" "${script_disassembler}" "${ABCD_NODE_EXECUTABLE}")
        add_executable(private_record_prefix_test tests/integration/private_record_prefix_test.cc)
        target_link_libraries(private_record_prefix_test PRIVATE cli_test_fixture abcd_json ZLIB::ZLIB)
        add_dependencies(private_record_prefix_test abc_structure environment_cleanup_test)
        add_test(NAME private_record_prefix_source_test COMMAND private_record_prefix_test
          $<TARGET_FILE:abc_structure> $<TARGET_FILE:environment_cleanup_test>
          "${CMAKE_CURRENT_BINARY_DIR}/private-record-prefix"
          "${script_compiler}" "${ABCD_NODE_EXECUTABLE}" "${script_disassembler}")
      endif()
    endif()
  endif()
  if(ABCD_BUILD_TOOLS AND Python3_Interpreter_FOUND AND
      EXISTS "${ABCD_SDK_COMPILER}")
    add_test(NAME staged_field_roundtrip_test COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/staged_field_roundtrip.py"
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures"
      "${CMAKE_CURRENT_BINARY_DIR}/staged-field-roundtrip" --temporary)
    add_test(NAME for_of_async_roundtrip_test COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/for_of_multiple_roundtrip.py"
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_composition"
      "${CMAKE_CURRENT_BINARY_DIR}/for-of-async-roundtrip" --temporary --fixture async --export collect --async)
    add_test(NAME for_of_user_try_roundtrip_test COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/for_of_multiple_roundtrip.py"
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_user_try"
      "${CMAKE_CURRENT_BINARY_DIR}/for-of-user-try-roundtrip" --temporary --fixture main)
    add_test(NAME for_of_multiple_roundtrip_test COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/for_of_multiple_roundtrip.py"
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_of_multiple"
      "${CMAKE_CURRENT_BINARY_DIR}/for-of-multiple-roundtrip" --temporary)
    add_test(NAME exception_throw_roundtrip_test COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/exception_throw_roundtrip.py"
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/exception_throw_domain"
      "${CMAKE_CURRENT_BINARY_DIR}/exception-throw-roundtrip" --temporary)
    add_test(NAME capture_scope_roundtrip_test COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/capture_scope_roundtrip.py"
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/capture_scope"
      "${CMAKE_CURRENT_BINARY_DIR}/capture-scope-roundtrip" --temporary)
  endif()
  if(ABCD_BUILD_TOOLS)
    add_executable(parameter_expressions_test tests/integration/parameter_expressions_test.cc)
    target_link_libraries(parameter_expressions_test PRIVATE sdk_roundtrip_support)
    add_dependencies(parameter_expressions_test abc_structure)
    add_test(NAME parameter_expression_source_test COMMAND parameter_expressions_test
      $<TARGET_FILE:abc_structure>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/parameter_expressions"
      "${CMAKE_CURRENT_BINARY_DIR}/parameter-expression-source"
      "${ABCD_NODE_EXECUTABLE}" "${script_compiler}" "${script_disassembler}")
    set_tests_properties(parameter_expression_source_test PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  add_executable(member_expression_default_test tests/unit/source/member_expression_default_test.cc)
  target_include_directories(member_expression_default_test PRIVATE tests/support)
  target_link_libraries(member_expression_default_test PRIVATE abcd_source)
  add_abc_profiles(member_expression_default member_expression_default_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/member_expression_defaults/@ABC_PROFILE@defaults.abc" 461)
  if(ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE)
    add_executable(member_expression_default_source_test tests/integration/member_expression_default_test.cc)
    target_link_libraries(member_expression_default_source_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(member_expression_default_source_test abc_structure member_expression_default_test)
    add_abc_profiles(member_expression_default_source member_expression_default_source_test
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:member_expression_default_test>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/member_expression_defaults/@ABC_PROFILE@defaults.abc"
      "${CMAKE_CURRENT_BINARY_DIR}/member-expression-default"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/member_expression_defaults/defaults.js"
      "${ABCD_NODE_EXECUTABLE}")
  endif()
  add_executable(class_accessor_tree_test tests/unit/source/class_accessor_tree_test.cc
    tests/unit/source/class_names_checks.cc)
  target_link_libraries(class_accessor_tree_test PRIVATE abcd_source abcd_corpus abcd_json)
  add_test(NAME class_accessor_tree_test COMMAND class_accessor_tree_test)
  add_test(NAME class_names_test COMMAND class_accessor_tree_test --class-names)
  add_executable(closed_class_fields_test tests/unit/source/closed_class_fields_test.cc)
  target_include_directories(closed_class_fields_test PRIVATE tests/support)
  target_link_libraries(closed_class_fields_test PRIVATE abcd_source)
  add_test(NAME closed_class_fields_test COMMAND closed_class_fields_test)
  add_executable(private_class_receiver_test tests/unit/source/private_class_receiver_test.cc)
  target_include_directories(private_class_receiver_test PRIVATE tests/support)
  target_link_libraries(private_class_receiver_test PRIVATE abcd_source)
  add_test(NAME private_class_receiver_test COMMAND private_class_receiver_test)
  add_executable(class_initializers_test tests/unit/source/class_initializers_test.cc)
  target_include_directories(class_initializers_test PRIVATE tests/support)
  target_link_libraries(class_initializers_test PRIVATE abcd_source)
  add_test(NAME class_initializers_test COMMAND class_initializers_test)
  add_test(NAME class_static_installations_test COMMAND class_initializers_test --static-installations)
  add_test(NAME class_overwrite_test COMMAND class_initializers_test --overwrites)
  add_test(NAME object_definitions_test COMMAND class_initializers_test --object-definitions)
  if(ABCD_BUILD_TOOLS AND EXISTS "${ABCD_SDK_COMPILER}")
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME class_key_placement_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_key_placement.mjs"
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}/class-key-placement")
      add_test(NAME dynamic_generator_members_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dynamic_generator_members.mjs"
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}/dynamic-generator-members")
    endif()
  endif()
  add_executable(class_prototype_test tests/unit/source/class_prototype_test.cc)
  target_include_directories(class_prototype_test PRIVATE tests/support)
  target_link_libraries(class_prototype_test PRIVATE abcd_source)
  add_test(NAME class_prototype_test COMMAND class_prototype_test)
  add_executable(evaluation_plan_test tests/unit/source/evaluation_plan_test.cc)
  target_link_libraries(evaluation_plan_test PRIVATE abcd_source)
  add_test(NAME evaluation_plan_test COMMAND evaluation_plan_test)
  add_executable(argument_evaluation_test tests/unit/source/argument_evaluation_test.cc)
  target_include_directories(argument_evaluation_test PRIVATE tests/support)
  target_link_libraries(argument_evaluation_test PRIVATE abcd_source)
  add_test(NAME argument_evaluation_test COMMAND argument_evaluation_test)
  add_executable(assignment_values_test tests/unit/source/assignment_values_test.cc)
  target_include_directories(assignment_values_test PRIVATE tests/support)
  target_link_libraries(assignment_values_test PRIVATE abcd_source)
  add_test(NAME assignment_values_test COMMAND assignment_values_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME assignment_phi_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_phi_source.mjs"
      $<TARGET_FILE:assignment_values_test>)
  endif()
  add_executable(call_plan_test tests/unit/source/call_plan_test.cc)
  target_include_directories(call_plan_test PRIVATE tests/support)
  target_link_libraries(call_plan_test PRIVATE abcd_source)
  add_test(NAME call_plan_test COMMAND call_plan_test)
  add_executable(tree_globals_test tests/unit/source/tree_globals_test.cc)
  target_link_libraries(tree_globals_test PRIVATE abcd_source)
  add_test(NAME tree_globals_test COMMAND tree_globals_test)
  add_executable(edge_copies_test tests/unit/source/edge_copies_test.cc)
  target_link_libraries(edge_copies_test PRIVATE abcd_source)
  add_test(NAME edge_copies_test COMMAND edge_copies_test)
  add_executable(phi_copies_test tests/unit/source/phi_copies_test.cc)
  target_link_libraries(phi_copies_test PRIVATE abcd_source)
  add_test(NAME phi_copies_test COMMAND phi_copies_test)
  add_executable(phi_call_test tests/unit/source/phi_call_test.cc)
  target_link_libraries(phi_call_test PRIVATE abcd_source)
  add_test(NAME phi_call_test COMMAND phi_call_test)
  add_executable(loop_forest_test tests/unit/source/loop_forest_test.cc)
  add_executable(array_phase_test tests/unit/source/array_phase_test.cc)
  target_include_directories(array_phase_test PRIVATE tests/support)
  target_link_libraries(array_phase_test PRIVATE abcd_source)
  add_test(NAME array_phase_test COMMAND array_phase_test)
  add_executable(array_initialization_test tests/unit/source/array_initialization_test.cc)
  target_link_libraries(array_initialization_test PRIVATE abcd_source)
  add_test(NAME array_initialization_test COMMAND array_initialization_test)
  add_executable(property_delete_tree_test tests/unit/source/property_delete_tree_test.cc)
  target_link_libraries(property_delete_tree_test PRIVATE abcd_source)
  add_test(NAME property_delete_tree_test COMMAND property_delete_tree_test)
  add_executable(this_property_tree_test tests/unit/source/this_property_tree_test.cc)
  target_include_directories(this_property_tree_test PRIVATE tests/support)
  target_link_libraries(this_property_tree_test PRIVATE abcd_source)
  add_test(NAME this_property_tree_test COMMAND this_property_tree_test)
  add_executable(native_new_target_test tests/unit/source/native_new_target_test.cc)
  target_include_directories(native_new_target_test PRIVATE tests/support)
  target_link_libraries(native_new_target_test PRIVATE abcd_source)
  add_test(NAME native_new_target_test COMMAND native_new_target_test)
  add_executable(isa_pool_super_test tests/unit/analysis/isa_pool_super_test.cc)
  target_include_directories(isa_pool_super_test PRIVATE tests/support)
  target_link_libraries(isa_pool_super_test PRIVATE abcd_source)
  add_test(NAME isa_pool_super_test COMMAND isa_pool_super_test)
  add_executable(super_store_test tests/unit/source/super_store_test.cc)
  target_link_libraries(super_store_test PRIVATE abcd_source)
  add_test(NAME super_store_test COMMAND super_store_test)
  add_test(NAME super_store_scale_test COMMAND super_store_test)
  add_executable(super_read_test tests/unit/source/super_read_test.cc)
  target_link_libraries(super_read_test PRIVATE abcd_source)
  add_test(NAME super_read_test COMMAND super_read_test)
  add_executable(indexed_define_test tests/unit/source/indexed_define_test.cc)
  target_link_libraries(indexed_define_test PRIVATE abcd_source)
  add_test(NAME indexed_define_test COMMAND indexed_define_test)
  add_executable(literal_plan_test tests/unit/source/literal_plan_test.cc)
  target_link_libraries(literal_plan_test PRIVATE abcd_source)
  add_test(NAME literal_plan_test COMMAND literal_plan_test)
  add_test(NAME object_spread_test COMMAND literal_plan_test --object-spreads)
  add_test(NAME object_proto_test COMMAND literal_plan_test --object-prototypes)
  add_test(NAME object_proto_scale_test COMMAND literal_plan_test --object-prototypes)
  add_test(NAME staged_activation_test COMMAND literal_plan_test --staged-activations)
  add_executable(staged_indexed_array_test tests/unit/source/staged_indexed_array_test.cc)
  target_link_libraries(staged_indexed_array_test PRIVATE abcd_source)
  add_test(NAME staged_indexed_array_test COMMAND staged_indexed_array_test)
  add_test(NAME staged_indexed_activation_test COMMAND literal_plan_test --indexed-activations)
  add_executable(literal_construct_test tests/integration/literal_construct.cc)
  target_include_directories(literal_construct_test PRIVATE tests/support)
  target_link_libraries(literal_construct_test PRIVATE abcd_source)
  add_test(NAME literal_construct_test COMMAND literal_construct_test)
  add_executable(literal_intrinsic_test tests/integration/literal_intrinsic.cc)
  target_include_directories(literal_intrinsic_test PRIVATE tests/support)
  target_link_libraries(literal_intrinsic_test PRIVATE abcd_source)
  add_test(NAME literal_intrinsic_test COMMAND literal_intrinsic_test)
  add_executable(numeric_identity_test tests/integration/numeric_identity.cc)
  target_include_directories(numeric_identity_test PRIVATE tests/support)
  target_link_libraries(numeric_identity_test PRIVATE abcd_source)
  add_test(NAME numeric_identity_test COMMAND numeric_identity_test)
  add_executable(language_constructors_test tests/integration/language_constructors.cc)
  target_include_directories(language_constructors_test PRIVATE tests/support)
  target_link_libraries(language_constructors_test PRIVATE abcd_source)
  add_test(NAME language_constructors_test COMMAND language_constructors_test)
  add_executable(preserved_constructor_test tests/unit/source/preserved_constructor_test.cc)
  target_include_directories(preserved_constructor_test PRIVATE tests/support)
  target_link_libraries(preserved_constructor_test PRIVATE abcd_source abcd_json)
  add_test(NAME base_constructor_receiver_test COMMAND preserved_constructor_test --base-receiver)
  add_executable(language_numeric_test tests/integration/language_numeric.cc)
  target_include_directories(language_numeric_test PRIVATE tests/support)
  target_link_libraries(language_numeric_test PRIVATE abcd_source)
  add_test(NAME language_numeric_test COMMAND language_numeric_test)
  add_executable(language_arithmetic_test tests/integration/language_arithmetic.cc)
  target_include_directories(language_arithmetic_test PRIVATE tests/support)
  target_link_libraries(language_arithmetic_test PRIVATE abcd_source)
  add_test(NAME language_arithmetic_test COMMAND language_arithmetic_test)
  add_executable(decision_cells_test tests/integration/decision_cells.cc)
  target_include_directories(decision_cells_test PRIVATE tests/support)
  target_link_libraries(decision_cells_test PRIVATE abcd_source)
  add_test(NAME decision_cells_test COMMAND decision_cells_test)
  add_executable(normal_literal_cells_test tests/integration/normal_literal_cells.cc)
  target_include_directories(normal_literal_cells_test PRIVATE tests/support)
  target_link_libraries(normal_literal_cells_test PRIVATE abcd_source)
  add_test(NAME normal_literal_cells_test COMMAND normal_literal_cells_test)
  add_executable(comparison_call_test tests/integration/comparison_call.cc)
  target_include_directories(comparison_call_test PRIVATE tests/support)
  target_link_libraries(comparison_call_test PRIVATE abcd_source)
  add_test(NAME comparison_call_test COMMAND comparison_call_test)
  if(ABCD_BUILD_TOOLS)
    add_executable(source_contract_cli_test tests/integration/source_contract_cli_test.cc)
    target_link_libraries(source_contract_cli_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(source_contract_cli_test abc_structure abc_semantic abc_scan abc_capability abc_index abc_modules)
    add_test(NAME source_contract_cli_test COMMAND source_contract_cli_test
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/object_methods/methods-O0.abc"
      $<TARGET_FILE:abc_scan> $<TARGET_FILE:abc_capability> $<TARGET_FILE:abc_index> $<TARGET_FILE:abc_modules>)
  endif()
  add_executable(numeric_conversion_test tests/integration/numeric_conversion.cc)
  target_include_directories(numeric_conversion_test PRIVATE tests/support)
  target_link_libraries(numeric_conversion_test PRIVATE abcd_source)
  add_test(NAME numeric_conversion_test COMMAND numeric_conversion_test)
  add_executable(number_conversion_test tests/integration/number_conversion.cc)
  target_include_directories(number_conversion_test PRIVATE tests/support)
  target_link_libraries(number_conversion_test PRIVATE abcd_source)
  add_test(NAME number_conversion_test COMMAND number_conversion_test)
  add_executable(legacy_negation_test tests/integration/legacy_negation.cc)
  target_include_directories(legacy_negation_test PRIVATE tests/support)
  target_link_libraries(legacy_negation_test PRIVATE abcd_source)
  # Its Node oracle also executes the newly complete partial-source fixtures.
  add_dependencies(legacy_negation_test partial_build_test partial_file_test)
  add_test(NAME legacy_negation_test COMMAND legacy_negation_test)
  add_executable(additive_value_test tests/unit/analysis/additive_value_test.cc)
  target_include_directories(additive_value_test PRIVATE tests/support)
  target_link_libraries(additive_value_test PRIVATE abcd_source)
  add_test(NAME additive_value_test COMMAND additive_value_test)
  add_executable(additive_expression_test tests/integration/additive_expression.cc)
  target_include_directories(additive_expression_test PRIVATE tests/support)
  target_link_libraries(additive_expression_test PRIVATE abcd_source)
  add_test(NAME additive_expression_test COMMAND additive_expression_test)
  add_executable(expression_precedence_test tests/integration/expression_precedence.cc)
  target_include_directories(expression_precedence_test PRIVATE tests/support)
  target_link_libraries(expression_precedence_test PRIVATE abcd_source)
  add_test(NAME expression_precedence_test COMMAND expression_precedence_test)
  add_executable(exponent_expression_test tests/integration/exponent_expression.cc)
  target_include_directories(exponent_expression_test PRIVATE tests/support)
  target_link_libraries(exponent_expression_test PRIVATE abcd_source)
  add_test(NAME exponent_expression_test COMMAND exponent_expression_test)
  add_executable(exponent_value_test tests/unit/analysis/exponent_value_test.cc)
  target_include_directories(exponent_value_test PRIVATE tests/support)
  target_link_libraries(exponent_value_test PRIVATE abcd_source)
  add_test(NAME exponent_value_test COMMAND exponent_value_test)
  add_executable(binary_initializer_test tests/integration/binary_initializer.cc)
  target_include_directories(binary_initializer_test PRIVATE tests/support)
  target_link_libraries(binary_initializer_test PRIVATE abcd_source)
  add_test(NAME binary_initializer_test COMMAND binary_initializer_test)
  add_executable(unary_initializer_test tests/integration/unary_initializer.cc)
  target_include_directories(unary_initializer_test PRIVATE tests/support)
  target_link_libraries(unary_initializer_test PRIVATE abcd_source)
  add_test(NAME unary_initializer_test COMMAND unary_initializer_test)
  add_executable(instanceof_expression_test tests/integration/instanceof_expression.cc)
  target_include_directories(instanceof_expression_test PRIVATE tests/support)
  target_link_libraries(instanceof_expression_test PRIVATE abcd_source)
  add_test(NAME instanceof_expression_test COMMAND instanceof_expression_test)
  add_executable(literal_binary_test tests/integration/literal_binary.cc)
  target_include_directories(literal_binary_test PRIVATE tests/support)
  target_link_libraries(literal_binary_test PRIVATE abcd_source)
  add_test(NAME literal_binary_test COMMAND literal_binary_test)
  add_executable(literal_global_test tests/integration/literal_global.cc)
  target_include_directories(literal_global_test PRIVATE tests/support)
  target_link_libraries(literal_global_test PRIVATE abcd_source)
  add_test(NAME literal_global_test COMMAND literal_global_test)
  add_executable(mixed_literal_test tests/integration/mixed_literal.cc)
  target_include_directories(mixed_literal_test PRIVATE tests/support)
  target_link_libraries(mixed_literal_test PRIVATE abcd_source)
  add_test(NAME mixed_literal_test COMMAND mixed_literal_test)
  add_executable(nested_selection_test tests/integration/nested_selection.cc)
  target_include_directories(nested_selection_test PRIVATE tests/support)
  target_link_libraries(nested_selection_test PRIVATE abcd_source)
  add_test(NAME nested_selection_test COMMAND nested_selection_test)
  add_executable(closure_schedule_test tests/integration/closure_schedule.cc)
  target_include_directories(closure_schedule_test PRIVATE tests/support)
  target_link_libraries(closure_schedule_test PRIVATE abcd_source)
  add_test(NAME closure_schedule_test COMMAND closure_schedule_test)
  add_executable(decision_prefix_test tests/integration/decision_prefix.cc)
  target_include_directories(decision_prefix_test PRIVATE tests/support)
  target_link_libraries(decision_prefix_test PRIVATE abcd_source)
  add_test(NAME decision_prefix_test COMMAND decision_prefix_test)
  add_executable(phased_decision_prefix_test tests/unit/source/phased_decision_prefix_test.cc)
  target_include_directories(phased_decision_prefix_test PRIVATE tests/support)
  target_link_libraries(phased_decision_prefix_test PRIVATE abcd_source)
  add_test(NAME phased_decision_prefix_test COMMAND phased_decision_prefix_test)
  add_test(NAME phased_protected_entry_test COMMAND phased_decision_prefix_test --protected-entry)
  add_test(NAME phased_verified_columns_test COMMAND phased_decision_prefix_test --verified-columns)
  add_test(NAME phased_decision_stages_test COMMAND phased_decision_prefix_test --stages-only)
  add_executable(decision_selection_prefix_test tests/unit/source/decision_selection_prefix_test.cc)
  target_include_directories(decision_selection_prefix_test PRIVATE tests/support)
  target_link_libraries(decision_selection_prefix_test PRIVATE abcd_source)
  add_test(NAME decision_selection_prefix_test COMMAND decision_selection_prefix_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME phased_decision_prefix_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_decision_prefix.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/phased_decision_prefix)
    if(ABCD_BUILD_TOOLS AND EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_decision_statements_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_decision_statements.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/phased_decision_prefix/statements.js)
      add_test(NAME decision_local_catch_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_local_catch.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME decision_native_iteration_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_native_iteration.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME loop_member_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_member_selection.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
    endif()
    add_cli_profiles(decision_selection_prefix_cli ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_selection_prefix.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_selection_prefix)
  endif()
  add_executable(family_array_test tests/integration/family_array.cc)
  target_include_directories(family_array_test PRIVATE tests/support)
  target_link_libraries(family_array_test PRIVATE abcd_source abcd_json)
  add_test(NAME family_array_test COMMAND family_array_test)
  add_executable(shared_condition_test tests/integration/shared_condition.cc)
  target_include_directories(shared_condition_test PRIVATE tests/support)
  target_link_libraries(shared_condition_test PRIVATE abcd_source abcd_json)
  add_test(NAME shared_condition_test COMMAND shared_condition_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME original_flow_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/original_flow.mjs $<TARGET_FILE:function_tree_test> $<TARGET_FILE:recovery_projection_test>)
    add_executable(flow_units_source_test tests/integration/flow_units_test.cc)
    target_link_libraries(flow_units_source_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(flow_units_source_test function_tree_test)
    add_test(NAME flow_units_source_test COMMAND flow_units_source_test
      $<TARGET_FILE:function_tree_test> "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_reference.mjs")
    add_executable(original_completion_source_test tests/integration/original_completion_source_test.cc)
    target_link_libraries(original_completion_source_test PRIVATE source_fixture)
    add_dependencies(original_completion_source_test original_completion_test)
    add_test(NAME original_completion_source_test COMMAND original_completion_source_test
      $<TARGET_FILE:original_completion_test> "${ABCD_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_reference.mjs")
    require_source_fixture(original_completion_source_test original_completion_test)
    add_test(NAME initialized_guard_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/initialized_guard.mjs $<TARGET_FILE:initialized_guard_test>)
    require_source_fixture(initialized_guard_source_test initialized_guard_test)
    add_test(NAME aggregate_flow_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/aggregate_flow.mjs $<TARGET_FILE:aggregate_flow_test>)
    require_source_fixture(aggregate_flow_source_test aggregate_flow_test)
    add_test(NAME property_flow_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/property_flow.mjs $<TARGET_FILE:property_flow_test>)
    add_test(NAME family_array_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/family_array.mjs
      $<TARGET_FILE:family_array_test> $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME shared_condition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_condition.mjs $<TARGET_FILE:shared_condition_test>)
    add_test(NAME literal_construct_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_construct.mjs $<TARGET_FILE:literal_construct_test>)
    add_test(NAME literal_intrinsic_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_intrinsic.mjs
      $<TARGET_FILE:literal_intrinsic_test> $<TARGET_FILE:literal_plan_test>)
    add_test(NAME literal_argument_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_argument.mjs $<TARGET_FILE:literal_construct_test>)
    add_test(NAME tree_global_scopes_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tree_global_scopes.mjs $<TARGET_FILE:tree_globals_test>)
    add_test(NAME literal_global_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_global.mjs
      $<TARGET_FILE:literal_global_test> $<TARGET_FILE:phased_literal_test>)
    add_test(NAME mixed_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/mixed_literal.mjs $<TARGET_FILE:mixed_literal_test>)
    add_test(NAME nested_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_selection.mjs $<TARGET_FILE:nested_selection_test>)
    add_test(NAME closure_schedule_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/closure_schedule.mjs $<TARGET_FILE:closure_schedule_test>)
  endif()
  add_executable(creator_requirements_test tests/unit/source/creator_requirements_test.cc)
  target_link_libraries(creator_requirements_test PRIVATE abcd_source)
  add_test(NAME creator_requirements_test COMMAND creator_requirements_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes)
  add_executable(phased_classes_test tests/unit/source/phased_classes_test.cc)
  target_link_libraries(phased_classes_test PRIVATE abcd_source)
  add_test(NAME phased_classes_test COMMAND phased_classes_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_classes/classes-O0.abc"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes")
  add_test(NAME phased_classes_o1_test COMMAND phased_classes_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_classes/classes-O1.abc"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes")
  add_test(NAME phased_classes_o1_width_test COMMAND phased_classes_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_classes/classes-O1.abc"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes/O1")
  add_executable(descendant_classes_test tests/unit/source/descendant_classes_test.cc)
  target_link_libraries(descendant_classes_test PRIVATE abcd_source)
  add_test(NAME descendant_classes_test COMMAND descendant_classes_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes)
  add_executable(creator_classes_test tests/unit/source/creator_classes_test.cc)
  target_link_libraries(creator_classes_test PRIVATE abcd_source)
  add_test(NAME creator_classes_test COMMAND creator_classes_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes)
  foreach(creator_suite IN ITEMS creator_requirements descendant_classes creator_classes)
    add_test(NAME ${creator_suite}_o1_test COMMAND ${creator_suite}_test
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes/O1")
  endforeach()
  add_executable(generator_replay_test tests/unit/source/generator_replay_test.cc)
  target_include_directories(generator_replay_test PRIVATE tests/support)
  target_link_libraries(generator_replay_test PRIVATE abcd_source)
  add_test(NAME generator_replay_test COMMAND generator_replay_test)
  add_executable(class_deferred_test tests/unit/source/class_deferred_test.cc)
  target_include_directories(class_deferred_test PRIVATE tests/support)
  target_link_libraries(class_deferred_test PRIVATE abcd_source)
  add_abc_profiles(class_deferred class_deferred_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_deferred/self@ABC_DASH_SUFFIX@.abc)
  add_executable(capture_plan_test tests/unit/source/capture_plan_test.cc)
  target_link_libraries(capture_plan_test PRIVATE abcd_source)
  add_test(NAME capture_plan_test COMMAND capture_plan_test)
  add_executable(capture_activation_test tests/unit/source/capture_activation_test.cc)
  target_link_libraries(capture_activation_test PRIVATE abcd_source)
  add_test(NAME capture_activation_test COMMAND capture_activation_test)
  add_executable(family_cells_test tests/unit/source/family_cells_test.cc)
  target_include_directories(family_cells_test PRIVATE tests/support)
  target_link_libraries(family_cells_test PRIVATE abcd_source)
  add_test(NAME family_cells_test COMMAND family_cells_test)
  add_executable(exception_capture_activation_test tests/unit/source/exception_capture_activation_test.cc)
  target_include_directories(exception_capture_activation_test PRIVATE tests/support)
  target_link_libraries(exception_capture_activation_test PRIVATE abcd_source)
  add_test(NAME exception_capture_activation_test COMMAND exception_capture_activation_test)
  add_executable(phased_capture_plan_test tests/unit/source/phased_capture_plan_test.cc)
  target_include_directories(phased_capture_plan_test PRIVATE tests/support)
  target_link_libraries(phased_capture_plan_test PRIVATE abcd_source)
  add_test(NAME phased_capture_plan_test COMMAND phased_capture_plan_test)
  add_executable(phased_cell_test tests/unit/source/phased_cell_test.cc)
  target_include_directories(phased_cell_test PRIVATE tests/support)
  target_link_libraries(phased_cell_test PRIVATE abcd_source)
  add_test(NAME phased_cell_test COMMAND phased_cell_test)
  add_executable(phased_initialization_test tests/unit/source/phased_initialization_test.cc)
  target_include_directories(phased_initialization_test PRIVATE tests/support)
  target_link_libraries(phased_initialization_test PRIVATE abcd_source)
  add_test(NAME phased_initialization_test COMMAND phased_initialization_test)
  add_executable(cell_plan_test tests/unit/source/cell_plan_test.cc)
  target_include_directories(cell_plan_test PRIVATE tests/support)
  target_link_libraries(cell_plan_test PRIVATE abcd_source)
  add_test(NAME cell_plan_test COMMAND cell_plan_test)
  add_executable(cell_tree_test tests/unit/source/cell_tree_test.cc)
  target_include_directories(cell_tree_test PRIVATE tests/support)
  target_link_libraries(cell_tree_test PRIVATE abcd_source)
  add_test(NAME cell_tree_test COMMAND cell_tree_test)
  add_test(NAME admitted_cell_environment_tree_test COMMAND cell_tree_test --admitted-environments)
  add_executable(initialized_guard_test tests/unit/source/initialized_guard_test.cc)
  target_include_directories(initialized_guard_test PRIVATE tests/support)
  target_link_libraries(initialized_guard_test PRIVATE abcd_source abcd_json)
  add_source_fixture(initialized_guard_test 16000000 120000 --source)
  add_executable(family_names_test tests/unit/source/family_names_test.cc)
  target_include_directories(family_names_test PRIVATE src/source tests/support)
  target_link_libraries(family_names_test PRIVATE abcd_source)
  add_test(NAME family_names_test COMMAND family_names_test)
  add_executable(creation_tree_context_test tests/unit/source/creation_tree_context_test.cc
    tools/tree_position_json.cc)
  target_include_directories(creation_tree_context_test PRIVATE tests/support)
  target_link_libraries(creation_tree_context_test PRIVATE abcd_source abcd_json)
  add_test(NAME creation_tree_context_test COMMAND creation_tree_context_test)
  add_executable(function_input_test tests/unit/source/function_input_test.cc)
  target_include_directories(function_input_test PRIVATE tests/support)
  target_link_libraries(function_input_test PRIVATE abcd_source)
  add_test(NAME function_input_test COMMAND function_input_test)
  add_executable(normal_initialization_test tests/unit/source/normal_initialization_test.cc)
  target_include_directories(normal_initialization_test PRIVATE tests/support)
  target_link_libraries(normal_initialization_test PRIVATE abcd_source abcd_json)
  add_test(NAME normal_initialization_test COMMAND normal_initialization_test)
  add_executable(module_initialization_test tests/unit/source/module_initialization_test.cc)
  target_include_directories(module_initialization_test PRIVATE tests/support)
  target_link_libraries(module_initialization_test PRIVATE abcd_source)
  add_test(NAME module_initialization_test COMMAND module_initialization_test)
  add_executable(module_reads_test tests/unit/source/module_reads_test.cc)
  target_link_libraries(module_reads_test PRIVATE abcd_source)
  add_test(NAME module_reads_test COMMAND module_reads_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME inactive_regions_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/inactive_regions.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:inactive_exception_test> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/inactive_regions)
    add_test(NAME phased_reachability_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_reachability.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/phased_reachability)
    add_test(NAME array_spread_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_spread.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/array_spread)
  add_test(NAME lazy_import_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lazy_import.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/lazy_import)
    add_test(NAME construction_replay_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/construction_replay.mjs
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/construction_replay)
    add_test(NAME approximate_import_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/approximate_import.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/approximate_import)
    add_test(NAME guarded_module_argument_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_module_argument.mjs
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_module_argument)
    add_test(NAME loop_receiver_prefix_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_receiver_prefix.mjs
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_prefix)
  endif()
  add_executable(lazy_module_test tests/unit/source/lazy_module_test.cc)
  target_include_directories(lazy_module_test PRIVATE tests/support)
  target_link_libraries(lazy_module_test PRIVATE abcd_source)
  add_test(NAME lazy_module_test COMMAND lazy_module_test)
  add_executable(module_guards_test tests/unit/source/module_guards_test.cc)
  target_include_directories(module_guards_test PRIVATE tests/support)
  target_link_libraries(module_guards_test PRIVATE abcd_source)
  add_test(NAME module_guards_test COMMAND module_guards_test)
  add_executable(phased_module_guards_test tests/unit/source/phased_module_guards_test.cc)
  target_include_directories(phased_module_guards_test PRIVATE tests/support)
  target_link_libraries(phased_module_guards_test PRIVATE abcd_source)
  add_source_fixture(phased_module_guards_test 16000000 120000 --emit)
  add_executable(phased_module_literal_test tests/unit/source/phased_module_literal_test.cc)
  target_include_directories(phased_module_literal_test PRIVATE tests/support)
  target_link_libraries(phased_module_literal_test PRIVATE abcd_source)
  add_test(NAME phased_module_literal_test COMMAND phased_module_literal_test)
  add_executable(phased_liveness_test tests/unit/source/phased_liveness_test.cc)
  target_include_directories(phased_liveness_test PRIVATE tests/support)
  target_link_libraries(phased_liveness_test PRIVATE abcd_source)
  add_test(NAME phased_liveness_test COMMAND phased_liveness_test)
  add_executable(module_scope_test tests/unit/source/module_scope_test.cc)
  target_include_directories(module_scope_test PRIVATE tests/support)
  target_link_libraries(module_scope_test PRIVATE abcd_source)
  add_test(NAME module_scope_test COMMAND module_scope_test)
  add_executable(record_tree_test tests/unit/source/record_tree_test.cc)
  add_executable(module_default_export_test tests/unit/source/module_default_export_test.cc)
  target_link_libraries(module_default_export_test PRIVATE abcd_source)
  add_test(NAME module_default_export_test COMMAND module_default_export_test)
  add_executable(module_binding_name_test tests/unit/source/module_binding_name_test.cc)
  target_link_libraries(module_binding_name_test PRIVATE abcd_source)
  add_test(NAME module_binding_name_test COMMAND module_binding_name_test)
  add_executable(cell_names_test tests/unit/source/cell_names_test.cc)
  target_link_libraries(cell_names_test PRIVATE abcd_source)
  add_test(NAME cell_names_test COMMAND cell_names_test)
  add_executable(local_import_branch_test tests/unit/source/local_import_branch_test.cc)
  target_include_directories(local_import_branch_test PRIVATE tests/support)
  target_link_libraries(local_import_branch_test PRIVATE abcd_source)
  add_test(NAME local_import_branch_test COMMAND local_import_branch_test)

  add_executable(repeated_entry_test tests/unit/source/repeated_entry_test.cc)
  target_include_directories(repeated_entry_test PRIVATE tests/support)
  target_link_libraries(repeated_entry_test PRIVATE abcd_source)
  add_test(NAME repeated_entry_test COMMAND repeated_entry_test)

  add_executable(shared_catch_entry_test tests/unit/source/shared_catch_entry_test.cc)
  target_include_directories(shared_catch_entry_test PRIVATE tests/support)
  target_link_libraries(shared_catch_entry_test PRIVATE abcd_source)
  add_test(NAME shared_catch_entry_test COMMAND shared_catch_entry_test)

  add_executable(stable_frame_children_test tests/unit/source/stable_frame_children_test.cc)
  target_include_directories(stable_frame_children_test PRIVATE tests/support)
  target_link_libraries(stable_frame_children_test PRIVATE abcd_source)
  add_test(NAME stable_frame_children_test COMMAND stable_frame_children_test)

  add_executable(receiver_frame_test tests/unit/source/receiver_frame_test.cc)
  target_include_directories(receiver_frame_test PRIVATE tests/support)
  target_link_libraries(receiver_frame_test PRIVATE abcd_source)
  add_test(NAME receiver_frame_test COMMAND receiver_frame_test)

  add_executable(frame_entry_test tests/unit/source/frame_entry_test.cc)
  target_include_directories(frame_entry_test PRIVATE tests/support)
  target_link_libraries(frame_entry_test PRIVATE abcd_source)
  add_test(NAME frame_entry_test COMMAND frame_entry_test)

  add_executable(conditional_export_test tests/unit/source/conditional_export_test.cc)
  target_include_directories(conditional_export_test PRIVATE tests/support)
  target_link_libraries(conditional_export_test PRIVATE abcd_source)
  add_test(NAME conditional_export_test COMMAND conditional_export_test)

  add_executable(record_import_tree_test tests/unit/source/record_import_tree_test.cc)
  target_link_libraries(record_import_tree_test PRIVATE abcd_source)
  add_test(NAME record_import_tree_test COMMAND record_import_tree_test)
  add_test(NAME record_source_contract_test COMMAND record_import_tree_test --contracts)
  add_test(NAME record_cleanup_entry_test COMMAND record_import_tree_test --cleanup-entry)
  add_test(NAME record_named_cell_test COMMAND record_import_tree_test --class-named-cell)
  add_test(NAME record_published_capture_test COMMAND record_import_tree_test --published-capture)
  add_test(NAME record_captured_default_test COMMAND record_import_tree_test --captured-default)
  add_test(NAME record_unused_captured_default_test COMMAND record_import_tree_test --unused-captured-default)
  if(ABCD_BUILD_TOOLS AND ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
    add_test(NAME captured_default_tdz_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_default_tdz.mjs $<TARGET_FILE:abc_structure>
      "${ABCD_SDK_COMPILER}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/captured_default_tdz/defaults.js)
  endif()
  add_test(NAME record_string_default_test COMMAND record_import_tree_test --string-default)
  add_test(NAME module_publication_window_test COMMAND record_import_tree_test --publication-window)
  target_link_libraries(record_tree_test PRIVATE abcd_source)
  add_test(NAME record_tree_test COMMAND record_tree_test)
  add_test(NAME hosted_identifier_export_test COMMAND record_tree_test hosted-export-name)
  add_test(NAME hosted_quoted_export_test COMMAND record_tree_test hosted-export-arbitrary)
  add_executable(module_store_tree_test tests/unit/source/module_store_tree_test.cc)
  target_include_directories(module_store_tree_test PRIVATE tests/support)
  target_link_libraries(module_store_tree_test PRIVATE abcd_source)
  add_test(NAME module_store_tree_test COMMAND module_store_tree_test)
  add_executable(module_store_phases_test tests/unit/source/module_store_phases_test.cc)
  target_include_directories(module_store_phases_test PRIVATE tests/support)
  target_link_libraries(module_store_phases_test PRIVATE abcd_source)
  add_test(NAME module_store_phases_test COMMAND module_store_phases_test)
  add_executable(module_evaluation_test tests/unit/source/module_evaluation_test.cc)
  target_include_directories(module_evaluation_test PRIVATE tests/support)
  target_link_libraries(module_evaluation_test PRIVATE abcd_source)
  add_test(NAME module_evaluation_test COMMAND module_evaluation_test)
  add_executable(selection_module_test tests/integration/selection_module.cc)
  target_include_directories(selection_module_test PRIVATE tests/support)
  target_link_libraries(selection_module_test PRIVATE abcd_source)
  add_test(NAME selection_module_test COMMAND selection_module_test)
  add_test(NAME phased_condition_links_scale_test COMMAND selection_module_test --condition-links-scale)
  add_test(NAME phased_module_selection_test COMMAND selection_module_test --phased-module-selection)
  add_test(NAME phased_prefix_escape_refusal_test COMMAND selection_module_test --phased-escaping-nullish-refusal)
  add_executable(module_aliases_test tests/unit/source/module_aliases_test.cc)
  target_include_directories(module_aliases_test PRIVATE tests/support)
  target_link_libraries(module_aliases_test PRIVATE abcd_source)
  add_test(NAME module_aliases_test COMMAND module_aliases_test)
  add_executable(function_values_test tests/unit/source/function_values_test.cc)
  target_include_directories(function_values_test PRIVATE tests/support)
  target_link_libraries(function_values_test PRIVATE abcd_source)
  add_test(NAME function_values_test COMMAND function_values_test)
  add_executable(capture_tree_test tests/unit/source/capture_tree_test.cc)
  target_include_directories(capture_tree_test PRIVATE tests/support)
  target_link_libraries(capture_tree_test PRIVATE abcd_source)
  add_test(NAME capture_tree_test COMMAND capture_tree_test)
  add_executable(function_expression_test tests/unit/source/function_expression_test.cc)
  target_include_directories(function_expression_test PRIVATE tests/support)
  target_link_libraries(function_expression_test PRIVATE abcd_source)
  add_test(NAME function_expression_test COMMAND function_expression_test)
  add_executable(numeric_update_tree_test tests/unit/source/numeric_update_tree_test.cc)
  target_include_directories(numeric_update_tree_test PRIVATE tests/support)
  target_link_libraries(numeric_update_tree_test PRIVATE abcd_source)
  add_test(NAME numeric_update_tree_test COMMAND numeric_update_tree_test)
  target_link_libraries(loop_forest_test PRIVATE abcd_source)
  add_test(NAME loop_forest_test COMMAND loop_forest_test)
  target_link_libraries(control_plan_test PRIVATE abcd_source)
  add_test(NAME control_plan_test COMMAND control_plan_test)
  target_link_libraries(value_phi_test PRIVATE abcd_analysis)
  add_test(NAME value_phi_test COMMAND value_phi_test)
  target_link_libraries(value_flow_test PRIVATE abcd_analysis)
  add_test(NAME value_flow_test COMMAND value_flow_test)
  target_link_libraries(value_simplify_test PRIVATE abcd_analysis)
  add_test(NAME value_simplify_test COMMAND value_simplify_test)
  target_include_directories(value_import_test PRIVATE tests/support)
  target_link_libraries(value_import_test PRIVATE abcd_analysis)
  add_test(NAME value_import_test COMMAND value_import_test)
  add_executable(value_call_import_test tests/unit/analysis/value_call_import_test.cc)
  target_include_directories(value_call_import_test PRIVATE src/analysis tests/support)
  target_link_libraries(value_call_import_test PRIVATE abcd_analysis)
  add_test(NAME value_call_import_test COMMAND value_call_import_test)
  add_executable(value_creation_import_test tests/unit/analysis/value_creation_import_test.cc)
  add_executable(iter_result_tree_test tests/unit/source/iter_result_test.cc)
  target_include_directories(iter_result_tree_test PRIVATE tests/support)
  target_link_libraries(iter_result_tree_test PRIVATE abcd_source)
  add_test(NAME iter_result_tree_test COMMAND iter_result_tree_test)
  add_executable(apply_construct_test tests/unit/source/apply_construct_test.cc)
  target_include_directories(apply_construct_test PRIVATE tests/support)
  target_link_libraries(apply_construct_test PRIVATE abcd_source)
  add_test(NAME apply_construct_test COMMAND apply_construct_test)
  add_executable(apply_function_file_test tests/unit/source/apply_function_file_test.cc)
  target_include_directories(apply_function_file_test PRIVATE tests/support)
  target_link_libraries(apply_function_file_test PRIVATE abcd_source abcd_json)
  add_test(NAME apply_function_file_test COMMAND apply_function_file_test)
  add_executable(class_member_gap_test tests/unit/source/class_member_gap_test.cc)
  target_include_directories(class_member_gap_test PRIVATE tests/support)
  target_link_libraries(class_member_gap_test PRIVATE abcd_source)
  add_test(NAME class_member_gap_test COMMAND class_member_gap_test)
  add_executable(rest_ownership_test tests/unit/source/rest_ownership_test.cc)
  target_include_directories(rest_ownership_test PRIVATE tests/support)
  target_link_libraries(rest_ownership_test PRIVATE abcd_source)
  add_test(NAME rest_ownership_test COMMAND rest_ownership_test)
  add_test(NAME rest_prefix_read_test COMMAND rest_ownership_test --prefix-read)
  add_test(NAME rest_guarded_prefix_test COMMAND rest_ownership_test --guarded-prefix)
  add_executable(phased_initialized_module_test tests/unit/source/phased_initialized_module_test.cc)
  target_include_directories(phased_initialized_module_test PRIVATE tests/support)
  target_link_libraries(phased_initialized_module_test PRIVATE abcd_source)
  add_test(NAME phased_initialized_module_test COMMAND phased_initialized_module_test)
  target_include_directories(value_creation_import_test PRIVATE src/analysis tests/support)
  target_link_libraries(value_creation_import_test PRIVATE abcd_analysis)
  add_test(NAME value_creation_import_test COMMAND value_creation_import_test)
  add_executable(value_lexical_import_test tests/unit/analysis/value_lexical_import_test.cc)
  target_include_directories(value_lexical_import_test PRIVATE src/analysis tests/support)
  target_link_libraries(value_lexical_import_test PRIVATE abcd_analysis)
  add_test(NAME value_lexical_import_test COMMAND value_lexical_import_test)
  add_executable(value_global_import_test tests/unit/analysis/value_global_import_test.cc)
  target_include_directories(value_global_import_test PRIVATE src/analysis tests/support)
  target_link_libraries(value_global_import_test PRIVATE abcd_analysis)
  add_test(NAME value_global_import_test COMMAND value_global_import_test)
  target_link_libraries(source_route_test PRIVATE abcd_source abcd_json)
  add_test(NAME source_route_test COMMAND source_route_test)
  add_executable(block_order_test tests/unit/analysis/block_order_test.cc)
  target_link_libraries(block_order_test PRIVATE abcd_analysis)
  add_test(NAME block_order_test COMMAND block_order_test)
  add_executable(phased_properties_test tests/unit/analysis/phased_properties_test.cc)
  target_link_libraries(phased_properties_test PRIVATE abcd_analysis)
  add_test(NAME phased_properties_test COMMAND phased_properties_test)
  add_executable(for_in_tree_test tests/unit/source/for_in_tree_test.cc)
  target_link_libraries(for_in_tree_test PRIVATE abcd_source)
  target_include_directories(for_in_tree_test PRIVATE tests/support)
  add_test(NAME for_in_tree_test COMMAND for_in_tree_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME for_in_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_SOURCE_DIR}/tests/integration/for_in_tree.mjs $<TARGET_FILE:for_in_tree_test>)
  endif()
  add_executable(for_in_plan_test tests/unit/source/for_in_plan_test.cc)
  add_executable(iterator_protocol_scan_test tests/unit/source/iterator_protocol_scan_test.cc)
  target_link_libraries(iterator_protocol_scan_test PRIVATE abcd_source abcd_json)
  target_include_directories(iterator_protocol_scan_test PRIVATE tests/support)
  function(add_iterator_protocol_profile suffix input read entry payload)
    add_test(NAME close_completion_probe${suffix}_test COMMAND close_completion_probe
      "${input}" 423 --control)
    set_tests_properties(close_completion_probe${suffix}_test PROPERTIES
      PASS_REGULAR_EXPRESSION "protocol-control units=")
    add_test(NAME close_loop_body_probe${suffix}_test COMMAND close_completion_probe
      "${input}" 451 --boundary)
    set_tests_properties(close_loop_body_probe${suffix}_test PROPERTIES
      PASS_REGULAR_EXPRESSION "entry-proof=1 port-proof=1 private-proof=1 region-proof=1")
    # Entry derivation now cuts before the enclosing close. Ownership remains
    # missing until shared completion storage and nested dispatch are verified.
    add_test(NAME close_completion_nested_gap${suffix}_test COMMAND close_completion_probe
      "${input}" 395)
    set_tests_properties(close_completion_nested_gap${suffix}_test PROPERTIES
      PASS_REGULAR_EXPRESSION "protocol=1 read=${read} entry=${entry} completion=3 payload=V${payload} obligation0=1 obligation1=1 obligation2=1 obligation3=1 obligation4=0:8")
    add_test(NAME for_of_evaluation${suffix}_test COMMAND for_of_evaluation_test
      "${input}")
    add_test(NAME for_of_iteration${suffix}_test COMMAND for_of_iteration_test
      "${input}")
    add_test(NAME for_of_identity${suffix}_test COMMAND for_of_identity_test
      "${input}")
    add_test(NAME protocol_topology${suffix}_test COMMAND protocol_topology_test
      "${input}")
    add_test(NAME iterator_protocol_scan${suffix}_test COMMAND iterator_protocol_scan_test
      "${input}")
  endfunction()
  set(protocol_dir "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/iterator_protocol")
  add_iterator_protocol_profile("" "${protocol_dir}/main.abc" 169 149 60)
  add_iterator_protocol_profile("_o1" "${protocol_dir}/O1/main.abc" 283 184 96)
  target_link_libraries(for_in_plan_test PRIVATE abcd_source abcd_json)
  target_include_directories(for_in_plan_test PRIVATE tests/support)
  add_test(NAME for_in_plan_test COMMAND for_in_plan_test)
  add_test(NAME for_in_evaluation_test COMMAND for_in_plan_test --evaluation)
  add_test(NAME for_in_emission_test COMMAND for_in_plan_test --emission)
  add_abc_profiles(for_in_emission_fixture for_in_plan_test --emission-file
    ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in/@ABC_PROFILE@loops.abc)
  add_abc_profiles(for_in_native_fixture for_in_plan_test --emission-file
    ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in/@ABC_PROFILE@native.abc)
  if(ABCD_NODE_EXECUTABLE)
    add_abc_profiles(for_in_source ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_SOURCE_DIR}/tests/integration/for_in_source.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in/@ABC_PROFILE@native.abc
      ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in/native.js
      ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in/@ABC_PROFILE@key_break.abc
      ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in/key_break.js)
    add_test(NAME for_in_guarded_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_SOURCE_DIR}/tests/integration/for_in_guarded_source.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_SOURCE_DIR}/tests/integration/fixtures/for_in)
  endif()
  add_test(NAME for_in_events_test COMMAND for_in_plan_test --events)
  add_abc_profiles(for_in_fixture for_in_plan_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/for_in/@ABC_PROFILE@loops.abc)
  add_executable(iteration_semantics_test tests/unit/analysis/iteration_semantics_test.cc)
  target_link_libraries(iteration_semantics_test PRIVATE abcd_analysis)
  target_include_directories(iteration_semantics_test PRIVATE tests/support)
  add_test(NAME iteration_semantics_test COMMAND iteration_semantics_test)
  add_executable(property_enumeration_test tests/unit/analysis/property_enumeration_test.cc)
  target_link_libraries(property_enumeration_test PRIVATE abcd_analysis)
  add_test(NAME property_enumeration_test COMMAND property_enumeration_test)
  add_executable(property_delete_test tests/unit/analysis/property_delete_test.cc)
  target_link_libraries(property_delete_test PRIVATE abcd_analysis)
  add_test(NAME property_delete_test COMMAND property_delete_test)
  add_executable(named_read_test tests/unit/analysis/named_read_test.cc)
  target_link_libraries(named_read_test PRIVATE abcd_analysis)
  add_test(NAME named_read_test COMMAND named_read_test)
  add_executable(named_write_test tests/unit/analysis/named_write_test.cc)
  target_link_libraries(named_write_test PRIVATE abcd_analysis)
  add_test(NAME named_write_test COMMAND named_write_test)
  add_executable(wide_call_test tests/unit/analysis/wide_call_test.cc)
  target_include_directories(wide_call_test PRIVATE src/analysis)
  target_link_libraries(wide_call_test PRIVATE abcd_source)
  add_test(NAME wide_call_test COMMAND wide_call_test)
  add_test(NAME wide_call_scale_test COMMAND wide_call_test)
  add_executable(ordinary_call_test tests/unit/analysis/ordinary_call_test.cc)
  target_link_libraries(ordinary_call_test PRIVATE abcd_source)
  add_test(NAME ordinary_call_test COMMAND ordinary_call_test)
  add_executable(transparent_rethrow_test tests/unit/analysis/transparent_rethrow_test.cc)
  target_link_libraries(transparent_rethrow_test PRIVATE abcd_analysis)
  add_test(NAME transparent_rethrow_test COMMAND transparent_rethrow_test)
  add_executable(constructor_call_test tests/unit/analysis/constructor_call_test.cc)
  target_link_libraries(constructor_call_test PRIVATE abcd_source)
  add_test(NAME constructor_call_test COMMAND constructor_call_test)
  add_executable(indexed_read_test tests/unit/analysis/indexed_read_test.cc)
  target_link_libraries(indexed_read_test PRIVATE abcd_analysis)
  add_test(NAME indexed_read_test COMMAND indexed_read_test)
  add_executable(indexed_property_test tests/unit/analysis/indexed_property_test.cc)
  target_include_directories(indexed_property_test PRIVATE tests/support)
  target_link_libraries(indexed_property_test PRIVATE abcd_analysis)
  add_test(NAME indexed_property_test COMMAND indexed_property_test)
  add_executable(indexed_write_test tests/unit/analysis/indexed_write_test.cc)
  target_link_libraries(indexed_write_test PRIVATE abcd_analysis)
  add_test(NAME indexed_write_test COMMAND indexed_write_test)
  add_executable(hole_guard_test tests/unit/analysis/hole_guard_test.cc)
  target_link_libraries(hole_guard_test PRIVATE abcd_analysis)
  add_test(NAME hole_guard_test COMMAND hole_guard_test)
  add_executable(lexical_test tests/unit/analysis/lexical_test.cc)
  target_link_libraries(lexical_test PRIVATE abcd_analysis)
  add_test(NAME lexical_test COMMAND lexical_test)
  add_executable(function_creation_test tests/unit/analysis/function_creation_test.cc)
  target_link_libraries(function_creation_test PRIVATE abcd_analysis)
  add_test(NAME function_creation_test COMMAND function_creation_test)
  add_executable(define_instruction_test tests/unit/analysis/define_instruction_test.cc)
  target_link_libraries(define_instruction_test PRIVATE abcd_analysis)
  add_test(NAME define_instruction_test COMMAND define_instruction_test)
  add_executable(method_attributes_test tests/unit/abc/method_attributes_test.cc)
  target_link_libraries(method_attributes_test PRIVATE abcd_abc)
  add_test(NAME method_attributes_test COMMAND method_attributes_test)
  add_executable(parameter_bindings_test
    tests/unit/source/parameter_bindings_test.cc)
  target_include_directories(parameter_bindings_test PRIVATE src/source tests/support)
  target_link_libraries(parameter_bindings_test PRIVATE abcd_source)
  add_test(NAME parameter_bindings_test COMMAND parameter_bindings_test)
  add_executable(array_constants_test tests/unit/source/array_constants_test.cc)
  target_include_directories(array_constants_test PRIVATE tests/support)
  target_link_libraries(array_constants_test PRIVATE abcd_source)
  add_test(NAME array_constants_test COMMAND array_constants_test)
  add_executable(member_installation_test tests/unit/source/member_installation_test.cc)
  target_link_libraries(member_installation_test PRIVATE abcd_source)
  add_test(NAME member_installation_test COMMAND member_installation_test)

  add_executable(object_buffer_test tests/unit/source/object_buffer_test.cc)
  target_include_directories(object_buffer_test PRIVATE tests/support src/source)
  target_link_libraries(object_buffer_test PRIVATE abcd_source)
  add_test(NAME object_buffer_test COMMAND object_buffer_test)
  add_executable(object_accessor_syntax_test tests/unit/source/object_accessor_syntax_test.cc)
  target_include_directories(object_accessor_syntax_test PRIVATE tests/support src)
  target_link_libraries(object_accessor_syntax_test PRIVATE abcd_source)
  add_test(NAME object_accessor_syntax_test COMMAND object_accessor_syntax_test)
  if(ABCD_NODE_EXECUTABLE)
    add_executable(isa_object_accessor_syntax_test tests/integration/object_accessor_syntax_test.cc)
    target_link_libraries(isa_object_accessor_syntax_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(isa_object_accessor_syntax_test object_accessor_syntax_test)
    add_test(NAME isa_object_accessor_syntax_test COMMAND isa_object_accessor_syntax_test
      $<TARGET_FILE:object_accessor_syntax_test> "${ABCD_NODE_EXECUTABLE}")
  endif()
  add_executable(object_creation_context_test tests/unit/source/object_creation_context_test.cc)
  target_include_directories(object_creation_context_test PRIVATE tests/support)
  target_link_libraries(object_creation_context_test PRIVATE abcd_source)
  add_test(NAME object_creation_context_test COMMAND object_creation_context_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/buffered_object_accessors)
  if(EXISTS "${ABCD_ES2ABC}")
    add_executable(object_creation_context_scale_test tests/isa/object_creation_context_scale_test.cc)
    target_link_libraries(object_creation_context_scale_test PRIVATE cli_test_fixture)
    add_test(NAME object_creation_context_scale_test COMMAND object_creation_context_scale_test
      $<TARGET_FILE:object_creation_context_test> "${ABCD_ES2ABC}")
  endif()
  add_executable(object_installation_flow_test tests/unit/source/object_installation_flow_test.cc)
  target_link_libraries(object_installation_flow_test PRIVATE abcd_source)
  add_test(NAME object_installation_flow_test COMMAND object_installation_flow_test)
  add_executable(object_forest_test tests/unit/source/object_forest_test.cc)
  target_include_directories(object_forest_test PRIVATE tests/support)
  target_link_libraries(object_forest_test PRIVATE abcd_source)
  add_test(NAME object_forest_test COMMAND object_forest_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/buffered_object_accessors)
  if(EXISTS "${ABCD_ES2ABC}")
    add_test(NAME object_forest_scale_test COMMAND object_creation_context_scale_test
      $<TARGET_FILE:object_forest_test> "${ABCD_ES2ABC}")
  endif()
  add_executable(object_property_order_test tests/unit/source/object_property_order_test.cc)
  target_include_directories(object_property_order_test PRIVATE tests/support)
  target_link_libraries(object_property_order_test PRIVATE abcd_source)
  add_test(NAME object_property_order_test COMMAND object_property_order_test)
  add_executable(object_descriptors_test tests/unit/source/object_descriptors_test.cc)
  target_include_directories(object_descriptors_test PRIVATE tests/support)
  target_link_libraries(object_descriptors_test PRIVATE abcd_source)
  add_test(NAME object_descriptors_test COMMAND object_descriptors_test)
  add_executable(class_initializer_file_test tests/integration/class_initializer_file.cc)
  target_link_libraries(class_initializer_file_test PRIVATE abcd_source abcd_corpus)
  add_executable(derived_cells_test tests/unit/source/derived_cells_test.cc)
  target_link_libraries(derived_cells_test PRIVATE abcd_source abcd_json)
  add_test(NAME derived_cells_test COMMAND derived_cells_test)
  add_executable(derived_capture_projection_test tests/integration/derived_capture_projection.cc)
  target_link_libraries(derived_capture_projection_test PRIVATE abcd_source abcd_corpus)
  add_executable(forward_derived_projection_test tests/integration/forward_derived_projection.cc)
  target_include_directories(forward_derived_projection_test PRIVATE src/source tests/support)
  target_link_libraries(forward_derived_projection_test PRIVATE abcd_source)
  add_executable(constructor_forwarding_test tests/integration/constructor_forwarding.cc)
  target_include_directories(constructor_forwarding_test PRIVATE src/source tests/support)
  target_link_libraries(constructor_forwarding_test PRIVATE abcd_source)
  add_abc_profiles(constructor_forwarding constructor_forwarding_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/constructor_forwarding/@ABC_PROFILE@fields.abc")
  add_executable(spread_derived_projection_test tests/integration/spread_derived_projection.cc)
  target_link_libraries(spread_derived_projection_test PRIVATE abcd_source abcd_corpus)
  add_executable(module_initialization_input_test tests/integration/module_initialization_input.cc)
  target_include_directories(module_initialization_input_test PRIVATE tests/support)
  target_link_libraries(module_initialization_input_test PRIVATE abcd_source abcd_corpus)
  add_executable(class_module_initialization_input_test tests/integration/class_module_initialization_input.cc)
  target_include_directories(class_module_initialization_input_test PRIVATE tests/support)
  target_link_libraries(class_module_initialization_input_test PRIVATE abcd_source abcd_corpus)
  add_executable(module_slot_set_test tests/unit/source/module_slot_set_test.cc)
  target_include_directories(module_slot_set_test PRIVATE tests/support)
  target_link_libraries(module_slot_set_test PRIVATE abcd_source)
  add_test(NAME module_slot_set_test COMMAND module_slot_set_test)
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
    add_test(NAME module_initialization_input_test COMMAND module_initialization_input_test
      ${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc)
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME module_initialized_read_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_initialized_read.mjs
        $<TARGET_FILE:module_initialization_input_test> ${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc)
    endif()
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    add_test(NAME class_module_initialization_input_test COMMAND class_module_initialization_input_test
      ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME class_module_initialized_read_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_module_initialized_read.mjs
        $<TARGET_FILE:class_module_initialization_input_test> ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
    endif()
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
    add_test(NAME derived_capture_projection_test COMMAND derived_capture_projection_test
      "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
    add_test(NAME spread_derived_projection_test COMMAND spread_derived_projection_test
      "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    add_test(NAME forward_derived_projection_test COMMAND forward_derived_projection_test
      "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    if(ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/entrybackupability/EntryBackupAbility.ts")
      add_test(NAME forward_constructor_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/forward_constructor.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/entrybackupability/EntryBackupAbility.ts")
    endif()
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    add_test(NAME class_initializer_file_test COMMAND class_initializer_file_test
      "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
  endif()
  add_executable(class_tree_sample tests/integration/class_tree_sample.cc)
  target_link_libraries(class_tree_sample PRIVATE abcd_source abcd_corpus)
  add_executable(constructor_tree_sample tests/integration/constructor_tree_sample.cc
    tests/integration/constructor_tail_syntax.cc tools/tree_position_json.cc)
  target_link_libraries(constructor_tree_sample PRIVATE abcd_source abcd_corpus abcd_json)
  add_executable(module_exports_test tests/unit/source/module_exports_test.cc)
  target_link_libraries(module_exports_test PRIVATE abcd_source)
  add_test(NAME module_exports_test COMMAND module_exports_test)
  add_executable(record_module_context_test
    tests/unit/source/record_module_context_test.cc)
  target_link_libraries(record_module_context_test PRIVATE abcd_source)
  add_test(NAME record_module_context_test COMMAND record_module_context_test)
  add_executable(module_enclosure_test tests/unit/source/module_enclosure_test.cc)
  target_link_libraries(module_enclosure_test PRIVATE abcd_source)
  add_test(NAME module_enclosure_test COMMAND module_enclosure_test)
  add_executable(phased_environment_test tests/unit/analysis/phased_environment_test.cc)
  target_include_directories(phased_environment_test PRIVATE tests/support)
  target_link_libraries(phased_environment_test PRIVATE abcd_analysis)
  add_test(NAME phased_environment_test COMMAND phased_environment_test)
  add_executable(phased_literal_test tests/unit/source/phased_literal_test.cc)
  target_include_directories(phased_literal_test PRIVATE tests/support)
  target_link_libraries(phased_literal_test PRIVATE abcd_source)
  add_test(NAME phased_literal_test COMMAND phased_literal_test)
  add_test(NAME staged_object_search_storage_test COMMAND phased_literal_test --object-search-storage)
  add_test(NAME literal_event_view_test COMMAND phased_literal_test --event-view)
  add_test(NAME literal_arm_availability_test COMMAND phased_literal_test --arm-availability)
  add_test(NAME phased_effect_availability_test COMMAND phased_literal_test --effect-availability)
  add_test(NAME phase_predicate_prefix_storage_test COMMAND phased_literal_test --predicate-prefix-storage)
  add_executable(branch_condition_test tests/unit/analysis/branch_condition_test.cc)
  target_link_libraries(branch_condition_test PRIVATE abcd_analysis)
  add_test(NAME branch_condition_test COMMAND branch_condition_test)
  add_executable(concurrent_metadata_test tests/unit/abc/concurrent_metadata_test.cc)
  target_link_libraries(concurrent_metadata_test PRIVATE abcd_abc)
  set(ABCD_CONCURRENT_INPUT "${ABCD_APP_SAMPLES}/harmonysample/projects/DocsSample/ArkTS/ArkTsConcurrent/ApplicationMultithreadingDevelopment/PracticalCasesSecond/artifacts/entry/default/default/modules/modules.abc")
  if(EXISTS "${ABCD_CONCURRENT_INPUT}")
    add_test(NAME concurrent_metadata_test COMMAND concurrent_metadata_test "${ABCD_CONCURRENT_INPUT}")
  endif()
  add_executable(concurrent_roundtrip_probe tests/unit/source/concurrent_roundtrip_probe.cc)
  target_link_libraries(concurrent_roundtrip_probe PRIVATE abcd_source abcd_json)
  add_executable(concurrent_async_test tests/unit/source/concurrent_async_test.cc)
  target_link_libraries(concurrent_async_test PRIVATE abcd_source)
  add_test(NAME concurrent_async_test COMMAND concurrent_async_test)
  add_abc_profiles(concurrent_async_file concurrent_async_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/concurrent_async/@ABC_PROFILE@functions.abc 124000)
  add_abc_profiles(concurrent_async_finally concurrent_async_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/concurrent_async/@ABC_PROFILE@finally.abc 182000)
  add_executable(phased_defaults_test tests/unit/source/phased_defaults_test.cc)
  target_include_directories(phased_defaults_test PRIVATE tests/support)
  target_link_libraries(phased_defaults_test PRIVATE abcd_source)
  add_test(NAME phased_defaults_test COMMAND phased_defaults_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_defaults/defaults-O0.abc)
  add_test(NAME phased_defaults_o1_test COMMAND phased_defaults_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_defaults/defaults-O1.abc)
  foreach(mode default o0 o1)
    add_test(NAME phased_defaults_iterator_${mode}_test COMMAND phased_defaults_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_empty_defaults/defaults-${mode}.abc)
  endforeach()
  foreach(size 200 201 400 800)
    add_test(NAME phased_defaults_scale_${size}_test COMMAND phased_defaults_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_defaults/scale${size}-O0.abc)
    add_test(NAME phased_defaults_scale_${size}_o1_test COMMAND phased_defaults_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_defaults/scale${size}-O1.abc)
  endforeach()
  add_executable(protocol_rebase_test tests/unit/source/protocol_rebase_test.cc)
  target_link_libraries(protocol_rebase_test PRIVATE abcd_source)
  add_test(NAME protocol_rebase_test COMMAND protocol_rebase_test)
  add_executable(array_pattern_acquisition_test tests/unit/source/array_pattern_acquisition_test.cc)
  target_link_libraries(array_pattern_acquisition_test PRIVATE abcd_source abcd_corpus)
  add_test(NAME array_pattern_acquisition_test COMMAND array_pattern_acquisition_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/patterns-O0.abc
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/async-loop-O2.abc
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/projected-loop-O2.abc
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/parameters-O2.abc)
  add_test(NAME array_pattern_acquisition_o1_test COMMAND array_pattern_acquisition_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/patterns-O1.abc
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/async-loop-O1.abc
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/projected-loop-O1.abc
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/array_patterns/parameters-O1.abc --no-reload)
  add_executable(concurrent_completion_test tests/unit/source/concurrent_completion_test.cc)
  target_link_libraries(concurrent_completion_test PRIVATE abcd_source)
  add_test(NAME concurrent_completion_test COMMAND concurrent_completion_test)
  add_executable(concurrent_references_test tests/unit/source/concurrent_references_test.cc)
  target_link_libraries(concurrent_references_test PRIVATE abcd_source)
  add_test(NAME concurrent_references_test COMMAND concurrent_references_test)
  add_executable(concurrent_notification_test tests/unit/analysis/concurrent_notification_test.cc)
  target_link_libraries(concurrent_notification_test PRIVATE abcd_analysis)
  add_test(NAME concurrent_notification_test COMMAND concurrent_notification_test)
  add_executable(concurrent_requests_test tests/unit/abc/concurrent_requests_test.cc)
  target_link_libraries(concurrent_requests_test PRIVATE abcd_abc)
  add_test(NAME concurrent_requests_test COMMAND concurrent_requests_test)
  add_executable(call_type_test tests/unit/abc/call_type_test.cc)
  target_link_libraries(call_type_test PRIVATE abcd_abc)
  add_test(NAME call_type_test COMMAND call_type_test)
  add_executable(frame_layout_test tests/unit/abc/frame_layout_test.cc)
  target_link_libraries(frame_layout_test PRIVATE abcd_abc)
  add_test(NAME frame_layout_test COMMAND frame_layout_test)
  add_executable(string_literal_test tests/unit/source/string_literal_test.cc)
  target_link_libraries(string_literal_test PRIVATE abcd_source cli_test_fixture)
  add_test(NAME string_literal_test COMMAND string_literal_test)
  add_executable(scalar_expression_test tests/unit/source/scalar_expression_test.cc)
  target_link_libraries(scalar_expression_test PRIVATE abcd_source)
  add_test(NAME scalar_expression_test COMMAND scalar_expression_test)
  set(ABCD_PAIRED_CORPUS_ROOT "" CACHE PATH "Paired ABC sample root")
  find_program(ABCD_NODE_EXECUTABLE node)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME iter_result_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iter_result_tree.mjs $<TARGET_FILE:iter_result_tree_test>)
    add_test(NAME iter_result_composition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iter_result_composition.mjs $<TARGET_FILE:iter_result_tree_test>)
    add_test(NAME apply_function_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/apply_function.mjs $<TARGET_FILE:apply_function_file_test>)
    add_test(NAME apply_construct_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/apply_construct.mjs $<TARGET_FILE:apply_construct_test>
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/construct_spread)
  endif()
  add_executable(computed_store_fixture tests/integration/computed_store_fixture.cc)
  add_executable(constant_group_fixture tests/integration/constant_group_fixture.cc
    tools/tree_position_json.cc)
  target_include_directories(constant_group_fixture PRIVATE tests/support)
  target_link_libraries(constant_group_fixture PRIVATE abcd_source abcd_json)
  add_executable(phased_input_actions_test tests/unit/source/phased_input_actions_test.cc)
  target_include_directories(phased_input_actions_test PRIVATE tests/support)
  target_link_libraries(phased_input_actions_test PRIVATE abcd_source abcd_json)
  add_test(NAME phased_input_actions_test COMMAND phased_input_actions_test)
  add_executable(invocation_flow_test tests/unit/source/invocation_flow_test.cc)
  target_include_directories(invocation_flow_test PRIVATE tests/support)
  target_link_libraries(invocation_flow_test PRIVATE abcd_source)
  add_test(NAME invocation_flow_test COMMAND invocation_flow_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME selection_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selection_module.mjs $<TARGET_FILE:selection_module_test>)
    add_test(NAME joint_selection_call_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/joint_selection_call.mjs $<TARGET_FILE:joint_selection_call_test>)
    add_test(NAME phased_call_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_call_selection.mjs $<TARGET_FILE:selection_module_test>)
    add_test(NAME phased_retained_input_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_retained_input.mjs $<TARGET_FILE:selection_module_test>)
    add_test(NAME phased_one_arm_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_module.mjs $<TARGET_FILE:selection_module_test> --one-arm)
    add_test(NAME phased_decision_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_module.mjs $<TARGET_FILE:selection_module_test> --phased)
    add_test(NAME decision_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_module.mjs $<TARGET_FILE:selection_module_test>)
    add_test(NAME decision_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_prefix.mjs $<TARGET_FILE:decision_prefix_test>)
    add_test(NAME empty_tail_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/empty_tail.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME branch_polarity_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/branch_polarity.mjs $<TARGET_FILE:logical_regions_test>)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/PasteBoard.ts")
      add_test(NAME pasteboard_storage_callback_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pasteboard_storage_callback.mjs $<TARGET_FILE:abc_structure>
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/PasteBoard.ts"
        "${CMAKE_CURRENT_BINARY_DIR}/pasteboard-storage-callback")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/entryability/EntryAbility.ts")
      add_test(NAME pasteboard_partial_callback_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pasteboard_partial_callback.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/entryability/EntryAbility.ts")
      add_test(NAME method_cell_names_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pasteboard_partial_callback.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/entryability/EntryAbility.ts" local-names)
      add_test(NAME pasteboard_breakpoint_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pasteboard_breakpoint.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/entryability/EntryAbility.ts")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/phone/src/main/ets/entryability/EntryAbility.ts")
        add_test(NAME entry_ability_records_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules --expose-internals
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/entry_ability_records.mjs $<TARGET_FILE:abc_semantic>
          ${ABCD_PAIRED_CORPUS_ROOT})
      endif()
    endif()
    add_test(NAME retained_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_selection.mjs $<TARGET_FILE:logical_regions_test>)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/entryability/EntryAbility.ts")
      add_test(NAME phased_retained_paired_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_selection_paired.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/entryability/EntryAbility.ts" --entry)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/abilities/TestAbility.ts")
      add_test(NAME retained_selection_paired_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_selection_paired.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/abilities/TestAbility.ts")
    endif()
    add_test(NAME expression_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/expression_snapshot.mjs $<TARGET_FILE:logical_regions_test>)
    add_cli_profiles(snapshot_candidates_cli ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/snapshot_candidates.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/snapshot_candidates)
    add_test(NAME eager_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/eager_snapshot.mjs $<TARGET_FILE:eager_snapshot_test>)
    add_test(NAME argument_prefix_snapshot_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/argument_prefix_snapshot.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/argument_prefix_snapshot)
    add_cli_profiles(logical_coverage_cli ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/logical_coverage.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/logical_coverage)
    add_test(NAME logical_regions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/logical_regions.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME decision_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_selection.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME forwarded_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/forwarded_selection.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME member_chain_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/member_chain.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME logical_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/logical_tree.mjs $<TARGET_FILE:logical_tree_test>)
    add_test(NAME defined_async_method_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/defined_async_method.mjs $<TARGET_FILE:class_accessor_tree_test>)
    add_test(NAME class_accessor_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_accessor_tree.mjs $<TARGET_FILE:class_accessor_tree_test>)
    add_test(NAME class_member_omissions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_member_omissions.mjs $<TARGET_FILE:class_accessor_tree_test>)
    add_executable(literal_runtime_test tests/integration/literal_runtime_test.cc)
    target_link_libraries(literal_runtime_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(literal_runtime_test array_constants_test literal_plan_test)
    add_test(NAME array_constants_source_test COMMAND literal_runtime_test constants
      $<TARGET_FILE:array_constants_test> "${ABCD_NODE_EXECUTABLE}")
    add_test(NAME literal_buffer_source_test COMMAND literal_runtime_test buffer
      $<TARGET_FILE:literal_plan_test> "${ABCD_NODE_EXECUTABLE}")
    add_test(NAME sparse_array_source_test COMMAND literal_runtime_test sparse
      $<TARGET_FILE:literal_plan_test> "${ABCD_NODE_EXECUTABLE}")
    add_test(NAME literal_call_source_test COMMAND literal_runtime_test calls
      $<TARGET_FILE:literal_plan_test> "${ABCD_NODE_EXECUTABLE}")
    # Independent reference preparation uses Node's vendored Acorn 8.15.0
    # through --expose-internals; the adapter asserts this pinned test identity.
    add_test(NAME class_reference_adapter_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_reference_test.mjs)
    add_test(NAME signature_shapes_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signature_shapes_test.mjs)
    add_test(NAME callable_signatures_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/callable_signatures_test.mjs)
    add_test(NAME graph_trace_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/graph_trace_test.mjs)
    add_test(NAME record_inventory_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_inventory_test.mjs)
    add_test(NAME module_surface_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_surface_test.mjs)
    add_test(NAME record_style_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_style_test.mjs)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/widgets.abc")
      add_test(NAME paired_signatures_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/paired_signatures.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT})
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/hot/src/main/ets/view/HotTitleView.ts")
      add_test(NAME ui_conditional_literals_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ui_conditional_literals.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
      add_test(NAME community_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/community_graph.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
      add_test(NAME community_ability_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/community_graph.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication --ability)
      # Serial tests own the machine; their independent worker processes run
      # in a bounded pool (tests/integration/worker_pool.mjs, 512 MiB heaps).
      set_tests_properties(community_graph_source_test community_ability_graph_source_test
        PROPERTIES RUN_SERIAL TRUE ENVIRONMENT ABCD_GRAPH_WORKERS=6)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/view/CommentItemView.ts")
      add_test(NAME comment_mixed_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/comment_mixed_literal.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/view/DetailPage.ts")
      add_test(NAME detail_nested_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/detail_nested_selection.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/phone/src/main/ets/view/TabContentView.ts")
      add_test(NAME tab_closure_schedule_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tab_closure_schedule.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/picture/src/main/ets/view/DetailVerticalView.ts")
      add_test(NAME vertical_decision_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/vertical_decision_module.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/view/CommentBarView.ts" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/view/CommentInputView.ts" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/pages/TestAbilityPage.ts")
      add_test(NAME class_root_captures_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_root_captures.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT})
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/entrybackupability/EntryBackupAbility.ts")
      add_test(NAME backup_class_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/backup_class_cells.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts)
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/entrybackupability/EntryBackupAbility.ts" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/entrybackupability/EntryBackupAbility.ts")
        add_test(NAME backup_records_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/backup_record_test.mjs $<TARGET_FILE:abc_semantic>
          ${ABCD_PAIRED_CORPUS_ROOT})
      endif()
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/widgets.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/widget/pages/WidgetCard.ts")
      add_test(NAME widget_global_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/widget_global_literal.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/ProgressBar.ts")
      add_test(NAME progressbar_cell_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/progressbar_cell_reference.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/pasteboard)
      add_test(NAME progressbar_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/progressbar_record.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/pasteboard)
      set_tests_properties(progressbar_record_source_test PROPERTIES RUN_SERIAL TRUE)
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/entryability/EntryAbility.ts")
        add_test(NAME entryability_load_error_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/entryability_load_error.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT}/pasteboard)
        set_tests_properties(entryability_load_error_source_test PROPERTIES RUN_SERIAL TRUE)
      endif()
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/PasteBoard.ts" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/ShareDitect.ts" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/PageA.ts" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/pages/PageB.ts" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/common/CommonConstants.ts")
        add_test(NAME rich_text_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/rich_text_record.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT}/pasteboard)
        set_tests_properties(rich_text_record_source_test PROPERTIES RUN_SERIAL TRUE)
      endif()
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/minigame/src/main/ets/view/Content.ts")
        add_test(NAME content_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/content_record.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
        # Parallel graph tests reserve as many CTest slots as worker processes.
        set_tests_properties(content_record_source_test PROPERTIES PROCESSORS 3 ENVIRONMENT ABCD_GRAPH_WORKERS=3)
        add_test(NAME class_family_gap_paired_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_family_gap_paired.mjs $<TARGET_FILE:abc_semantic>
          ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc
          ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/minigame/src/main/ets/view/Content.ts)
      endif()
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
         EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
        add_test(NAME viewmodel_batch_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/viewmodel_batch.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT})
        add_test(NAME static_class_batch_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_class_batch.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT})
      endif()
      add_test(NAME class_accessors_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_accessors.mjs $<TARGET_FILE:class_initializer_file_test>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
      add_test(NAME derived_constructor_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_constructor.mjs $<TARGET_FILE:class_initializer_file_test>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
      add_test(NAME derived_class_heritage_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_constructor.mjs $<TARGET_FILE:class_initializer_file_test>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc --extends)
      add_test(NAME navmap_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/navmap.mjs $<TARGET_FILE:class_initializer_file_test>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
      add_test(NAME index_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/index_record.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
      add_test(NAME navigation_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/navigation_graph.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
      add_test(NAME minigame_navigation_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/navigation_graph.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive --minigame)
      add_test(NAME window_navigation_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/navigation_graph.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive --window)
      set_tests_properties(navigation_graph_source_test minigame_navigation_graph_source_test
        PROPERTIES PROCESSORS 3 ENVIRONMENT ABCD_GRAPH_WORKERS=3)
      set_tests_properties(window_navigation_graph_source_test PROPERTIES RUN_SERIAL TRUE ENVIRONMENT ABCD_GRAPH_WORKERS=8)
      # Four disjoint case ranges preserve the complete graph matrix while
      # keeping each directed integration job inside the existing CTest timeout.
      # The large graph workers must not compete with other CTest jobs: two
      # parallel replays timed out at different batches, whose isolated replay
      # passed (re-confirmed 2026-10-28: four parallel shards saturate 10 cores
      # and other graph workers then miss their 60 s limit). Each shard owns
      # the machine and runs its independent batches in a bounded pool of 8
      # worker processes (worker_pool.mjs); every batch keeps its 60 s limit.
      # Unchanged inputs reuse the passing verdict through result_cache.mjs.
      foreach(ABCD_SHOPPING_GRAPH_SHARD RANGE 0 3)
        add_test(NAME shopping_navigation_graph_source_test_${ABCD_SHOPPING_GRAPH_SHARD}
          COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/navigation_graph.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT}/Immersive --all-views ${ABCD_SHOPPING_GRAPH_SHARD} 4)
        set_tests_properties(shopping_navigation_graph_source_test_${ABCD_SHOPPING_GRAPH_SHARD}
          PROPERTIES RUN_SERIAL TRUE ENVIRONMENT ABCD_GRAPH_WORKERS=8)
      endforeach()
      add_test(NAME initial_render_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/initial_render.mjs $<TARGET_FILE:class_initializer_file_test>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
      add_test(NAME local_model_batch_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/local_model_batch.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
      add_test(NAME homemodel_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/homemodel_record.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
      add_test(NAME shopping_viewmodels_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shopping_viewmodels.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
      add_test(NAME value_static_class_record_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_static_class_record.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/constants/CommonConstants.ts)
      add_test(NAME static_fields_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_fields.mjs $<TARGET_FILE:class_initializer_file_test>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/constants/CommonConstants.ts)
      add_test(NAME class_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_tree.mjs $<TARGET_FILE:class_tree_sample>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/shopping/src/main/ets/model/IconInfoModel.ts")
      add_test(NAME constructor_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_tree.mjs $<TARGET_FILE:constructor_tree_sample>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/constants/CommonConstants.ts"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/shopping/src/main/ets/model/HomeModel.ts")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
        add_test(NAME constructor_tail_completion_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_tail_completion.mjs $<TARGET_FILE:constructor_tree_sample>
          "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
      endif()
      add_test(NAME value_class_record_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_class_record.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      add_test(NAME value_barrel_record_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_barrel_record.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src")
      add_test(NAME value_constants_record_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_constants_record.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/constants/Constants.ts")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/Breakpoint.ts")
      add_test(NAME immersive_breakpoint_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/immersive_breakpoint_record.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/Breakpoint.ts")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/WindowUtil.ts")
      add_test(NAME window_partial_members_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/window_partial_members.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/WindowUtil.ts")
    endif()
    add_test(NAME record_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_tree.mjs $<TARGET_FILE:record_tree_test>)
    add_test(NAME module_entry_initialization_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_entry_initialization.mjs $<TARGET_FILE:record_tree_test>)
    if(EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME module_abrupt_completion_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_abrupt_completion.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME invocation_catch_state_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/invocation_catch_state.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
    endif()
    add_test(NAME anonymous_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/anonymous_module.mjs $<TARGET_FILE:record_import_tree_test>)
    add_test(NAME module_family_print_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_family_print.mjs $<TARGET_FILE:module_family_print_test>)
    add_test(NAME retained_literal_arm_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_literal_arm.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/retained_literal_arm)
    add_test(NAME decision_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_literal.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_literal)
    add_test(NAME awaited_iteration_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/awaited_iteration.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/awaited_iteration)
    add_test(NAME captured_postfix_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_postfix_arguments.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/captured_postfix_arguments)
    add_test(NAME nullish_call_values_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nullish_call_values.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/joint_selection
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/nullish_call_values)
    add_test(NAME joint_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/joint_selection.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/joint_selection)
    add_test(NAME logical_reference_routes_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/logical_reference_routes.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/logical_reference_routes)
    add_test(NAME native_literal_catch_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/native_literal_catch.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/native_literal_catch)
    add_test(NAME native_member_updates_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/native_member_updates.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/native_member_updates)
    add_test(NAME member_constructor_values_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/member_constructor_values.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/member_constructor_values)
    add_test(NAME nested_literal_arm_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_literal_arm.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/nested_literal_arm)
    add_test(NAME literal_arm_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_arm.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/literal_arm)
    add_test(NAME rest_declarations_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/rest_declarations.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/rest_declarations)
    if(EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME class_initializer_captures_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_initializer_captures.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME class_field_closures_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_field_closures.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME retained_predicate_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_predicate_operands.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME local_selection_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/local_selection_reference.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME joined_call_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/joined_call_reference.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME argument_snapshot_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/argument_snapshot_prefix.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME shared_argument_immediates_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_argument_immediates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phase_argument_immediate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phase_argument_immediate.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_reference_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_reference_selection.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME selected_predicate_call_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_predicate_call.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME retained_reference_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_predicate_operands.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR} reference)
      add_test(NAME iterator_tdz_destination_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iterator_tdz_destination.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_default_boundaries_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_default_boundaries.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME initialized_literal_arms_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/initialized_literal_arms.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME nested_literal_call_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_literal_call_reference.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME completed_literal_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_literal_call_reference.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR} completed-literals)
      add_test(NAME phased_literal_children_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_literal_call_reference.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR} phased-children)
      add_test(NAME literal_member_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_member_receiver.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME captured_literal_phi_arms_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_literal_phi_arms.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME assignment_store_input_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_store_input.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME module_iterator_initialization_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_iterator_initialization.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_phi_argument_catch_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_phi_argument_catch.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_literal_field_root_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_field_root.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME literal_selection_order_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_selection_order.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_deferred_scope_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_deferred_scope.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME deferred_decision_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/deferred_decision_cells.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME conditional_argument_module_guard_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_argument_module_guard.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME conditional_argument_keep_edges_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_argument_keep_edges.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME selected_constructor_suffix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_constructor_suffix.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME nested_reference_prefix_ownership_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_reference_prefix_ownership.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_nested_literal_interval_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_nested_literal_interval.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME predicate_literal_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/predicate_literal_prefix.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME entry_loop_selections_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/entry_loop_selections.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME staged_numeric_updates_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_numeric_updates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME iterator_close_transport_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iterator_close_transport.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME iterator_exit_copies_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iterator_exit_copies.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME iterator_close_returns_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iterator_close_returns.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME terminal_close_frame_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/terminal_close_frame.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME nested_iterator_break_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_iterator_break.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        $<TARGET_FILE:completion_ports_test>)
      add_test(NAME projected_loop_exit_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/projected_loop_exit.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME iterator_exhaustion_sequence_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/iterator_exhaustion_sequence.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME static_field_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_field_selection.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME class_initializer_module_reads_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_initializer_module_reads.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${ABCD_SDK_DISASM}")
      add_test(NAME logical_reference_ownership_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/logical_reference_ownership.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME nested_reference_shared_join_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_reference_shared_join.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME committed_selection_composition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/committed_selection_composition.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME postfix_assignment_retry_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/postfix_assignment_retry.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME independent_assignment_retry_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/independent_assignment_retry.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_ancestor_call_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_ancestor_call_prefix.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_nested_call_scope_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_nested_call_scope.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_nested_predicate_scope_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_nested_predicate_scope.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_argument_dispatch_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_argument_dispatch.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME phased_imported_comparison_operand_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_imported_comparison_operand.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME phased_eager_argument_order_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_eager_argument_order.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME phased_literal_immediates_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_immediates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME notification_awaited_selection_compiled_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/notification_awaited_selection.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}" --compiled)
      add_test(NAME await_selection_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/await_selection_arguments.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME conditional_argument_arithmetic_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_argument_arithmetic.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME literal_field_values_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_field_values.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_nested_literal_fields_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_nested_literal_fields.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME selected_native_literal_arms_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_native_literal_arms.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME phased_optional_literal_projection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_optional_literal_projection.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME guarded_literal_references_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_literal_references.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_retained_arrays_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_retained_arrays.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_mixed_literal_commits_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_mixed_literal_commits.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_BINARY_DIR})
      add_test(NAME combined_literal_staging_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/combined_literal_staging.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME phased_array_phi_ownership_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_array_phi_ownership.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME checked_literal_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_literal_operands.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME uninitialized_module_exports_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/uninitialized_module_exports.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        "${ABCD_SDK_COMPILER}"
        "${ABCD_ISA_GENERATED_DIR}/abcd/abc/generated_isa.h")
      add_test(NAME module_namespace_collisions_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_namespace_collisions.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME buffered_method_cardinality_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/buffered_module_methods.mjs --compile-many
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME mixed_literal_construction_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/mixed_literal_construction.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME literal_catch_snapshots_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_catch_snapshots.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME array_suspension_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_suspension.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME handler_continuations_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/handler_continuations.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_array_spread_selections_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_array_spread_selections.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME array_spread_arm_effects_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_spread_arm_effects.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME shared_array_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_array_operands.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME sendable_class_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_class_operands.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME selected_nested_spread_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_nested_spread_arguments.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME conditional_array_catch_state_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_array_catch_state.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_BINARY_DIR}")
      add_test(NAME phased_optional_array_spread_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_optional_array_spread.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_literal_predicates_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_saved_predicates_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        saved-predicate)
      add_test(NAME normal_parallel_phi_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        normal-parallel)
      add_test(NAME construction_arm_parallel_copies_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        construction-arm-copies)
      add_test(NAME retained_object_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        retained-objects)
      add_test(NAME child_construction_interval_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        child-construction)
      add_test(NAME nested_selection_parallel_copy_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        parallel-copy-suffix)
      add_test(NAME enclosing_argument_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        enclosing-references)
      add_test(NAME forwarded_predicate_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_predicates.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        forwarded-predicates)
      add_test(NAME loop_in_initializer_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_in_initializer.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_nested_array_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_nested_array_selection.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_forwarded_immediate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_forwarded_immediate.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_argument_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_argument_prefix.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME phased_literal_arm_staging_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_arm_staging.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME implicit_constructor_return_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/implicit_constructor_return.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME rest_declarations_roundtrip_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/rest_declarations.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/rest_declarations --round-trip)
      add_test(NAME captured_defaults_with_rest_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_defaults_with_rest.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
    endif()
    add_test(NAME lexical_cell_correspondence_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lexical_cell_correspondence.mjs
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/lexical_cell_correspondence)
    add_test(NAME staged_indexed_array_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_indexed_array.mjs
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/staged_indexed_array $<TARGET_FILE:abc_semantic>)
    add_test(NAME staged_activation_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_activation.mjs
      $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/staged_activation)
    add_test(NAME call_spread_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/call_spread.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:isa_coverage_probe>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/call_spread)
    add_test(NAME test_environment_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_environment.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>)
    add_test(NAME name_setting_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/name_setting_literal.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:isa_coverage_probe> $<TARGET_FILE:module_family_print_test>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/named_properties)
    add_test(NAME native_function_names_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/native_function_names.mjs $<TARGET_FILE:module_family_print_test>)
    add_test(NAME default_callable_exports_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/default_callable_exports.mjs
      $<TARGET_FILE:record_import_tree_test> $<TARGET_FILE:module_family_print_test>)
    add_test(NAME class_declarations_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_declarations.mjs $<TARGET_FILE:record_import_tree_test>)
    add_test(NAME record_import_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_import_tree.mjs $<TARGET_FILE:record_import_tree_test>)
    add_test(NAME module_writer_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_writer.mjs $<TARGET_FILE:record_import_tree_test>)
    add_test(NAME module_store_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_store_tree.mjs $<TARGET_FILE:module_store_tree_test>)
    add_test(NAME module_store_phases_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_store_phases.mjs $<TARGET_FILE:module_store_phases_test>)
    add_test(NAME derived_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_cells.mjs $<TARGET_FILE:derived_cells_test>)
    add_test(NAME literal_closure_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_cells.mjs $<TARGET_FILE:derived_cells_test> --literal)
    add_test(NAME unguarded_derived_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_cells.mjs $<TARGET_FILE:derived_cells_test> --unguarded)
    add_test(NAME unguarded_literal_closure_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_cells.mjs $<TARGET_FILE:derived_cells_test> --literal --unguarded)
    add_test(NAME derived_literal_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_literal_receiver.mjs $<TARGET_FILE:derived_cells_test>)
    add_test(NAME unguarded_derived_literal_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_literal_receiver.mjs $<TARGET_FILE:derived_cells_test> --unguarded)
    add_test(NAME captured_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test>)
    add_test(NAME forwarded_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --forwarded)
    add_test(NAME unguarded_captured_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --unguarded)
    add_test(NAME unguarded_forwarded_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --forwarded --unguarded)
    add_test(NAME reversed_captured_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed)
    add_test(NAME reversed_forwarded_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed --forwarded)
    add_test(NAME unguarded_reversed_captured_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed --unguarded)
    add_test(NAME unguarded_reversed_forwarded_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed --forwarded --unguarded)
    add_test(NAME reversed_initialization_captured_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed-initialization)
    add_test(NAME reversed_initialization_forwarded_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed-initialization --forwarded)
    add_test(NAME unguarded_reversed_initialization_captured_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed-initialization --unguarded)
    add_test(NAME unguarded_reversed_initialization_forwarded_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_receiver.mjs $<TARGET_FILE:derived_cells_test> --reversed-initialization --forwarded --unguarded)
    add_test(NAME tail_completions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tail_completions.mjs $<TARGET_FILE:module_family_print_test>)
    add_test(NAME optional_access_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_access.mjs $<TARGET_FILE:optional_access_test>)
    add_test(NAME optional_member_spine_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_member_spine.mjs $<TARGET_FILE:optional_member_spine_test>)
    add_test(NAME optional_postfix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_postfix.mjs $<TARGET_FILE:optional_postfix_test>)
    add_test(NAME optional_postfix_decode_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_postfix.mjs $<TARGET_FILE:optional_postfix_decode_test> --decoded)
    add_test(NAME optional_continuation_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_optional_calls.mjs --tree $<TARGET_FILE:optional_continuation_test>)
    add_test(NAME optional_abrupt_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_abrupt.mjs $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/optional_abrupt)
    add_test(NAME optional_statement_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_statement.mjs $<TARGET_FILE:optional_statement_test>)
    add_executable(forward_source_test tests/integration/forward_source_test.cc)
    target_link_libraries(forward_source_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(forward_source_test forward_tree_test forward_layout_test)
    foreach(shape IN ITEMS tree layout)
      add_test(NAME forward_${shape}_source_test COMMAND forward_source_test
        ${shape} $<TARGET_FILE:forward_${shape}_test> "${ABCD_NODE_EXECUTABLE}")
    endforeach()
    add_test(NAME optional_composition_effects_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_composition_effects.mjs $<TARGET_FILE:optional_composition_test>)
    add_test(NAME nullish_fallback_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nullish_fallback.mjs $<TARGET_FILE:nullish_fallback_test>)
    add_test(NAME snapshot_syntax_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/snapshot_syntax.mjs $<TARGET_FILE:snapshot_syntax_test>)
    add_test(NAME snapshot_optional_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/snapshot_optional.mjs $<TARGET_FILE:snapshot_optional_test>)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/minigame/src/main/ets/view/Content.ts")
      add_test(NAME parameter_origins_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/parameter_origins.mjs $<TARGET_FILE:abc_structure>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/minigame/src/main/ets/view/Content.ts")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/WindowUtil.ts")
      add_test(NAME window_numeric_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/window_numeric.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/WindowUtil.ts")
      add_test(NAME window_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/window_record.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/WindowUtil.ts")
      add_test(NAME window_optional_call_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/window_optional_call.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/commons/src/main/ets/utils/WindowUtil.ts")
    endif()
    add_test(NAME nullish_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nullish_selection.mjs $<TARGET_FILE:nullish_selection_test>)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/entryability/EntryAbility.ts")
      add_test(NAME retained_call_nullish_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_call_nullish.mjs $<TARGET_FILE:abc_semantic>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/entryability/EntryAbility.ts")
      add_test(NAME immersive_ability_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/immersive_ability.mjs $<TARGET_FILE:abc_structure>
        "${ABCD_PAIRED_CORPUS_ROOT}/Immersive")
      set_tests_properties(immersive_ability_graph_source_test PROPERTIES RUN_SERIAL TRUE)
    endif()
    add_test(NAME phased_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_cells.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_computed_call_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --computed-call)
    add_test(NAME phased_computed_conditional_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --computed)
    add_test(NAME phased_all_path_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_all_path_literal.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_all_path_array_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_all_path_literal.mjs $<TARGET_FILE:phased_literal_test> --array)
    add_test(NAME phased_object_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_object_operands.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_arm_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_arm_selection.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_selection_predicate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_selection_predicate.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_predicate_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_predicate_prefix.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_selection_unary_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --selection-unary)
    add_test(NAME phased_selection_barrier_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --selection-barrier)
    add_test(NAME phased_conditional_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --conditional)
    add_test(NAME phased_staged_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_staged_read_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --read)
    add_test(NAME phased_early_phi_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_staged_literal.mjs $<TARGET_FILE:phased_literal_test> --early-phi)
    add_test(NAME phased_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME binary_initializer_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_initializer.mjs $<TARGET_FILE:binary_initializer_test> $<TARGET_FILE:exponent_value_test> $<TARGET_FILE:exponent_expression_test>)
    add_test(NAME numeric_identity_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/number_conversion.mjs $<TARGET_FILE:numeric_identity_test>)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc")
      add_test(NAME language_constructors_paired_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --experimental-vm-modules ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/language_constructors.mjs
        $<TARGET_FILE:abc_semantic> ${ABCD_PAIRED_CORPUS_ROOT})
      add_test(NAME language_arithmetic_paired_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --experimental-vm-modules ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/language_arithmetic_paired.mjs
        $<TARGET_FILE:abc_structure> ${ABCD_PAIRED_CORPUS_ROOT})
      add_test(NAME decision_cells_paired_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --experimental-vm-modules ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_cells_paired.mjs
        $<TARGET_FILE:abc_structure> ${ABCD_PAIRED_CORPUS_ROOT})
      add_test(NAME normal_literal_cells_paired_test COMMAND ${ABCD_NODE_EXECUTABLE}
        --experimental-vm-modules ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/normal_literal_cells_paired.mjs
        $<TARGET_FILE:abc_structure> ${ABCD_PAIRED_CORPUS_ROOT})
    endif()
    add_test(NAME language_numeric_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/language_numeric.mjs $<TARGET_FILE:language_numeric_test>)
    add_test(NAME language_arithmetic_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/language_arithmetic.mjs $<TARGET_FILE:language_arithmetic_test>)
    add_test(NAME decision_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_cells.mjs $<TARGET_FILE:decision_cells_test>)
    add_test(NAME normal_literal_cells_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/normal_literal_cells.mjs $<TARGET_FILE:normal_literal_cells_test>)
    add_test(NAME comparison_call_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/comparison_call.mjs $<TARGET_FILE:comparison_call_test>)
    add_test(NAME numeric_conversion_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/numeric_conversion.mjs $<TARGET_FILE:numeric_conversion_test>)
    add_test(NAME number_conversion_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/number_conversion.mjs $<TARGET_FILE:number_conversion_test>)
    add_test(NAME legacy_negation_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/legacy_negation.mjs $<TARGET_FILE:legacy_negation_test>
      $<TARGET_FILE:partial_build_test> $<TARGET_FILE:partial_file_test>)
    add_executable(numeric_runtime_test tests/integration/numeric_runtime_test.cc)
    target_link_libraries(numeric_runtime_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(numeric_runtime_test additive_expression_test additive_value_test quotient_value_test)
    add_test(NAME additive_expression_source_test COMMAND numeric_runtime_test additive
      $<TARGET_FILE:additive_expression_test> "${ABCD_NODE_EXECUTABLE}" $<TARGET_FILE:additive_value_test>)
    add_test(NAME expression_precedence_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/expression_precedence.mjs $<TARGET_FILE:expression_precedence_test>)
    add_test(NAME boolean_context_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/boolean_context.mjs $<TARGET_FILE:expression_precedence_test>)
    add_test(NAME normal_initialization_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/normal_initialization.mjs $<TARGET_FILE:normal_initialization_test>)
    add_test(NAME boolean_choice_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/boolean_choice.mjs $<TARGET_FILE:expression_precedence_test>)
    add_test(NAME predicate_polarity_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/predicate_polarity.mjs $<TARGET_FILE:expression_precedence_test>)
    add_test(NAME postfix_expression_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/postfix_expression.mjs $<TARGET_FILE:expression_precedence_test>)
    add_test(NAME instanceof_expression_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/instanceof_expression.mjs $<TARGET_FILE:instanceof_expression_test>)
    add_test(NAME unary_initializer_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unary_initializer.mjs $<TARGET_FILE:phased_literal_test> $<TARGET_FILE:unary_initializer_test>)
    add_test(NAME literal_binary_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_binary.mjs $<TARGET_FILE:literal_binary_test>)
    add_test(NAME literal_cell_guard_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_cell_guard.mjs $<TARGET_FILE:phased_literal_test>)
    add_test(NAME phased_nested_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_nested_literal.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_unary_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_unary_literal.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_literal_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_literal_arguments.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_buffered_lexical_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_buffered_lexical.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME module_enclosure_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/module_enclosure.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_arguments.mjs
      $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_module.mjs $<TARGET_FILE:phased_module_guards_test>)
    require_source_fixture(phased_module_source_test phased_module_guards_test)
    add_test(NAME phased_module_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_module_literal.mjs $<TARGET_FILE:phased_module_literal_test>)
    add_test(NAME numeric_update_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/numeric_update_tree.mjs $<TARGET_FILE:numeric_update_tree_test>)
    add_test(NAME try_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/try_tree.mjs
      $<TARGET_FILE:try_tree_test>)
    add_test(NAME exception_tree_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_tree.mjs
      $<TARGET_FILE:exception_copies_test> $<TARGET_FILE:exception_plan_test>)
    add_test(NAME outlined_handler_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_tree.mjs
      --outlined-handler $<TARGET_FILE:exception_plan_test>)
    add_test(NAME result_saved_composition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/result_saved_composition.mjs $<TARGET_FILE:result_saved_composition_test>)
    add_test(NAME literal_phi_catch_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_phi_catch.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/literal_phi_catch)
    add_test(NAME accessor_arguments_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/accessor_arguments.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/accessor_arguments)
    add_test(NAME optional_statement_head_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/optional_statement_head.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/optional_statement_head)
    add_test(NAME result_saved_literals_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/result_saved_literals.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/result_saved_literals)
    add_test(NAME exception_result_saves_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_result_saves.mjs
      $<TARGET_FILE:exception_copies_test>)
    add_test(NAME control_composition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/control_composition.mjs $<TARGET_FILE:control_composition_test>)
    add_test(NAME exception_outer_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_outer.mjs $<TARGET_FILE:control_composition_test>)
    add_test(NAME completion_baseline_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/completion_baseline.mjs $<TARGET_FILE:control_composition_test>)
    add_test(NAME shared_await_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_await.mjs $<TARGET_FILE:control_composition_test>)
    add_test(NAME predicate_partition_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/predicate_partition.mjs $<TARGET_FILE:predicate_partition_test>)
    add_test(NAME phase_copy_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phase_copy.mjs $<TARGET_FILE:phase_copy_test>)
    add_test(NAME loop_condition_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_condition.mjs $<TARGET_FILE:loop_syntax_test>)
    add_test(NAME loop_transition_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --stack-size=4096
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_transition.mjs $<TARGET_FILE:loop_transition_test>)
    add_test(NAME loop_initializer_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --stack-size=4096
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_initializer.mjs $<TARGET_FILE:loop_initializer_test>)
    add_test(NAME binding_initializer_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --stack-size=4096
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binding_initializer.mjs $<TARGET_FILE:binding_initializer_test>)
    add_test(NAME declaration_value_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --stack-size=4096
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/declaration_value.mjs $<TARGET_FILE:declaration_value_test>)
    add_test(NAME binding_interference_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binding_interference.mjs $<TARGET_FILE:binding_interference_test>)
    add_test(NAME statement_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --stack-size=4096
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/statement_snapshot.mjs $<TARGET_FILE:statement_snapshot_test>)
    add_test(NAME definition_elision_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/definition_elision.mjs $<TARGET_FILE:definition_elision_test>)
    add_test(NAME stored_result_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --stack-size=4096
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/stored_result.mjs $<TARGET_FILE:stored_result_test>)
    add_test(NAME local_initializer_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/local_initializer.mjs $<TARGET_FILE:local_initializer_test>)
    require_source_fixture(binding_initializer_source_test binding_initializer_test)
    require_source_fixture(declaration_value_source_test declaration_value_test)
    require_source_fixture(definition_elision_source_test definition_elision_test)
    require_source_fixture(loop_initializer_source_test loop_initializer_test)
    require_source_fixture(statement_snapshot_source_test statement_snapshot_test)
    require_source_fixture(stored_result_source_test stored_result_test)
    require_source_fixture(local_initializer_source_test local_initializer_test)
    require_source_fixture(binding_interference_source_test binding_interference_test)
    require_source_fixture(snapshot_optional_source_test snapshot_optional_test)
    require_source_fixture(nullish_selection_source_test nullish_selection_test)
    add_test(NAME loop_exit_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_exits.mjs $<TARGET_FILE:loop_exit_test>)
    if(ABCD_BUILD_TOOLS AND EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME loop_exit_nesting_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_exit_nesting.mjs" $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/loop_exit_nesting.js")
    endif()
    add_test(NAME shared_loop_exit_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_loop_exit.mjs $<TARGET_FILE:loop_exit_test>)
    add_test(NAME shared_loop_landings_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_loop_landings.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/shared_loop_landings)
    add_test(NAME observable_optional_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/observable_optional.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME shared_decision_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_decision.mjs $<TARGET_FILE:loop_exit_test> --normal)
    add_test(NAME phased_shared_decision_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_decision.mjs $<TARGET_FILE:control_composition_test>)
    add_test(NAME phased_shared_decision_refusal_test COMMAND control_composition_test --effectful-decision)
    add_test(NAME decision_snapshots_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_snapshots.mjs $<TARGET_FILE:control_composition_test>)
    add_test(NAME phased_shared_loop_exit_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_loop_exit.mjs $<TARGET_FILE:control_composition_test> --phased)
    add_test(NAME loop_closure_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/loop_closures.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_await_capture_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_await_captures.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_async_arrow_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_await_captures.mjs $<TARGET_FILE:loop_closure_file_test> --arrow)
    add_test(NAME file_async_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_arguments.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_frame_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_frame.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_method_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_method.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME file_generator_prelude_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_prelude.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_finally_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_finally.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME preserved_completion_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/preserved_completions.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME preserved_delegate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_delegate.mjs $<TARGET_FILE:loop_closure_file_test> --preserved)
    add_test(NAME preserved_constructor_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/preserved_constructors.mjs $<TARGET_FILE:preserved_constructor_test>)
    add_test(NAME preserved_async_generator_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_generator_yield.mjs $<TARGET_FILE:loop_closure_file_test> --preserved)
    add_test(NAME file_generator_branches_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_branches.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_return_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_return.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_delegate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_delegate.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_async_generator_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_generator_prefix.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_async_generator_await_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_generator_await.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_async_generator_yield_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_generator_yield.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_return_suspend_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_return_suspend.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_generator_return_loop_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_generator_return_loop.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_async_arrow_finally_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_await_finally.mjs $<TARGET_FILE:loop_closure_file_test> --reuse --arrow)
    add_test(NAME file_async_frame_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_frame.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME rest_invocation_loop_test COMMAND class_tree_context_test --rest-loop-json)
    add_test(NAME rest_invocation_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/rest_invocation.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME file_rest_method_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_rest_method.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME file_async_method_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_async_method.mjs $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME file_await_finally_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_await_finally.mjs $<TARGET_FILE:loop_closure_file_test>)
    add_test(NAME file_await_finally_suspend_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_await_finally.mjs $<TARGET_FILE:loop_closure_file_test> --suspending)
    add_test(NAME file_await_finally_reuse_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/file_await_finally.mjs $<TARGET_FILE:loop_closure_file_test> --reuse)
    if(ABCD_BUILD_TOOLS)
      set(suspension_sdk "${ABCD_TEST_SDK}")
      set(suspension_compiler "${ABCD_SDK_COMPILER}")
      set(suspension_runtime "${suspension_sdk}/previewer/common/bin")
      set(suspension_references "${CMAKE_CURRENT_SOURCE_DIR}/references/openharmony/arkcompiler")
      if(APPLE AND EXISTS "${suspension_compiler}" AND EXISTS "${suspension_runtime}/libark_jsruntime.dylib"
          AND EXISTS "${suspension_references}/ets_runtime/ecmascript/napi/include/jsnapi.h")
        add_executable(ark_previewer_oracle tests/support/ark_previewer_oracle.cc)
        target_compile_features(ark_previewer_oracle PRIVATE cxx_std_20)
        target_compile_definitions(ark_previewer_oracle PRIVATE
          NDEBUG PANDA_TARGET_MACOS USE_CMS_GC=0 USE_STICKY_CMS_GC=0)
        target_compile_options(ark_previewer_oracle PRIVATE -Wno-c++11-narrowing)
        target_include_directories(ark_previewer_oracle PRIVATE
          "${suspension_references}/ets_runtime"
          "${suspension_references}/runtime_core/libpandabase/include"
          "${suspension_references}/runtime_core/common_interfaces")
        target_link_libraries(ark_previewer_oracle PRIVATE "${suspension_runtime}/libark_jsruntime.dylib")
        set_target_properties(ark_previewer_oracle PROPERTIES BUILD_RPATH "${suspension_runtime}")
        add_test(NAME break_close_frame_ark_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/break_close_frame.mjs
          $<TARGET_FILE:abc_structure> "${suspension_compiler}"
          $<TARGET_FILE:ark_previewer_oracle> ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME isa_object_rest_ark_roundtrip_test COMMAND isa_object_rest_source_test
          --ark-oracle $<TARGET_FILE:ark_previewer_oracle> $<TARGET_FILE:abc_structure> "${suspension_compiler}")
        set_tests_properties(isa_object_rest_ark_roundtrip_test PROPERTIES TIMEOUT 60)
        if(EXISTS "${ABCD_SDK_DISASM}")
          add_test(NAME generator_destination_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_destination.mjs
            $<TARGET_FILE:abc_structure> "${suspension_compiler}" "${ABCD_SDK_DISASM}"
            $<TARGET_FILE:ark_previewer_oracle> ${CMAKE_CURRENT_BINARY_DIR})
          set_tests_properties(generator_destination_source_test PROPERTIES TIMEOUT 60)
        endif()
      endif()
      foreach(suspension_case IN ITEMS await await_catch generator generator_finally async_generator_finally)
        foreach(optimization IN ITEMS 0 1 2)
          set(suspension_test shared_suspension_${suspension_case}_O${optimization})
          set(suspension_oracle)
          if(suspension_case STREQUAL "async_generator_finally" AND TARGET ark_previewer_oracle)
            set(suspension_oracle ${suspension_compiler} $<TARGET_FILE:ark_previewer_oracle>)
          endif()
          add_test(NAME ${suspension_test} COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_suspension.mjs
            $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/shared_suspension
            ${suspension_case} ${optimization} ${suspension_oracle})
          set_tests_properties(${suspension_test} PROPERTIES TIMEOUT 60)
        endforeach()
      endforeach()
    endif()
    add_test(NAME phased_method_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_method.mjs
      $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME phased_input_actions_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_input_actions.mjs $<TARGET_FILE:phased_input_actions_test>)
    add_test(NAME argument_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/argument_snapshot.mjs
      $<TARGET_FILE:creation_tree_context_test> $<TARGET_FILE:class_tree_context_test>)
    add_test(NAME family_names_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/family_names.mjs $<TARGET_FILE:family_names_test>)
    add_test(NAME deferred_capture_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/deferred_capture.mjs
      $<TARGET_FILE:creation_tree_context_test>)
    add_test(NAME boolean_conversion_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/boolean_conversion.mjs
      $<TARGET_FILE:logical_regions_test>)
    add_test(NAME boolean_phi_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/boolean_phi.mjs $<TARGET_FILE:logical_regions_test>)
    add_test(NAME constant_group_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constant_group.mjs
      $<TARGET_FILE:constant_group_fixture>)
  endif()
  target_include_directories(computed_store_fixture PRIVATE tests/support)
  target_link_libraries(computed_store_fixture PRIVATE abcd_source)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME computed_store_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/computed_store.mjs
      $<TARGET_FILE:computed_store_fixture>)
  endif()
  if(ABCD_NODE_EXECUTABLE AND ABCD_BUILD_TOOLS)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/abilities/PushMessageAbility.ts")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/service/VoipCallService.ts")
        add_test(NAME push_ability_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/push_ability_record.mjs $<TARGET_FILE:abc_semantic>
          ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc
          ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/abilities/PushMessageAbility.ts)
        add_test(NAME push_graph_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/push_graph.mjs $<TARGET_FILE:abc_structure>
          ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts)
        set_tests_properties(push_graph_source_test PROPERTIES RUN_SERIAL TRUE)
      endif()
      add_test(NAME push_registration_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/push_registration.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc
        ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/abilities/PushMessageAbility.ts)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/src/entry/src/main/ets/service/VoipCallService.ts")
      add_test(NAME voip_service_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/voip_service.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/default/src/main/ets/pages/fullScreenImmersive/componentPageImmersive/MiniGame.ts")
      add_test(NAME minigame_optional_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/minigame_optional.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/Immersive_src/shopping/src/main/ets/view/Home.ts")
      add_test(NAME home_decision_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/home_decision_prefix.mjs $<TARGET_FILE:abc_structure>
        ${ABCD_PAIRED_CORPUS_ROOT}/Immersive)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/rank/src/main/ets/view/HotListView.ts")
      add_test(NAME hotlist_string_defaults_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/hotlist_string_defaults.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/rank/src/main/ets/view/HotListItemView.ts")
      add_test(NAME hotitem_retained_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/hotitem_retained_selection.mjs $<TARGET_FILE:abc_semantic>
        ${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/hot/src/main/ets/view/FollowView.ts")
        add_test(NAME comparison_call_paired_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/comparison_call_paired.mjs
          $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication")
      endif()
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/base/src/main/ets/utils/Logger.ts")
        add_test(NAME value_community_logger_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_logger_record.mjs
          $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc"
          "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/base/src/main/ets/utils/Logger.ts"
          20495 45ffdc7d5075b4de3f1c6860dcbc929bae048097af4478d09136afbec1b6c5a8 CommunityApplication)
      endif()
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/base/src/main/ets/constants/BreakpointType.ts")
        add_test(NAME value_breakpoint_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_breakpoint_record.mjs
          $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc"
          "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/base/src/main/ets/constants/BreakpointType.ts")
      endif()
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/viewmodel/CardArrayViewModel.ts")
        add_test(NAME value_card_array_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_card_array_record.mjs
          $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc"
          "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/viewmodel/CardArrayViewModel.ts")
      endif()
      add_test(NAME comment_item_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/comment_item_source.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc"
        "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/base/src/main/ets/viewmodel/CommentViewModel.ts")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      add_test(NAME value_backup_immersive_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_backup_methods.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        9516 8de95a4c6579b38133367422d43ffac146cba5e8222a874df4c3d7942380dc6a)
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/common/Logger.ts")
        add_test(NAME value_logger_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_logger_record.mjs
          $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
          "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/pasteboard_src/src/main/ets/common/Logger.ts")
      endif()
      add_test(NAME value_backup_pasteboard_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_backup_methods.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        5465 854fb0d9bbc1df0e0e9b2ab4b0b5adedaf78831561dbe8692e323128f572ba9e)
      add_test(NAME home_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/home_record.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
      add_test(NAME pagea_record_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pagea_record.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
      if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/detail/src/main/ets/view/DetailPage.ts"
          AND EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/src/rank/src/main/ets/view/HotListView.ts")
        add_test(NAME selection_truth_records_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selection_truth_records.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication")
      endif()
      add_test(NAME value_rest_methods_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_rest_methods.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
      add_test(NAME value_tree_pasteboard_slice_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_tree_slice.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc"
        7586 854fb0d9bbc1df0e0e9b2ab4b0b5adedaf78831561dbe8692e323128f572ba9e pathStack)
      add_test(NAME value_tree_call_slice_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_call_slice.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      add_test(NAME phased_family_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_family_cli.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      add_test(NAME value_tree_immersive_slice_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_tree_slice.mjs
        $<TARGET_FILE:abc_semantic> "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        21082 8de95a4c6579b38133367422d43ffac146cba5e8222a874df4c3d7942380dc6a buttonText)
    endif()
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc")
    endif()
    if(ABCD_NODE_EXECUTABLE)
      if(ABCD_BUILD_TOOLS)
        add_test(NAME constructor_record_sample_test COMMAND ${CMAKE_COMMAND}
          "-DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>"
          "-DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
          "-DABCD_NODE=${ABCD_NODE_EXECUTABLE}"
          -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_record.cmake)
      endif()
    endif()
  endif()
  add_executable(record_function_test
    tests/unit/source/record_function_test.cc)
  target_link_libraries(record_function_test PRIVATE abcd_source)
  add_test(NAME record_function_test COMMAND record_function_test)
  if(ABCD_NODE_EXECUTABLE)
    if(ABCD_BUILD_TOOLS AND EXISTS "${ABCD_SDK_COMPILER}")
      add_test(NAME hosted_literal_receiver_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/hosted_literal_receiver.mjs
        $<TARGET_FILE:record_function_test> $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}")
    endif()
    add_executable(record_function_runtime_test tests/integration/record_function_runtime_test.cc)
    target_link_libraries(record_function_runtime_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(record_function_runtime_test record_function_test)
    add_test(NAME record_function_js_test COMMAND record_function_runtime_test functions
      $<TARGET_FILE:record_function_test> "${ABCD_NODE_EXECUTABLE}")
    add_test(NAME record_function_construct_js_test COMMAND record_function_runtime_test constructed
      $<TARGET_FILE:record_function_test> "${ABCD_NODE_EXECUTABLE}")
  endif()
  if(ABCD_NODE_EXECUTABLE)
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc")
    endif()
    if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      add_test(NAME paired_home_model_record_source_test COMMAND ${CMAKE_COMMAND}
        "-DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>"
        "-DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "-DABCD_NODE=${ABCD_NODE_EXECUTABLE}"
        "-DABCD_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_home_model.mjs"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_home_model.cmake)
      add_test(NAME paired_model_record_source_test COMMAND ${CMAKE_COMMAND}
        "-DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>"
        "-DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "-DABCD_INDEX=${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus/paired-index.json"
        "-DABCD_NODE=${ABCD_NODE_EXECUTABLE}"
        "-DABCD_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_model_calls.mjs"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_model_calls.cmake)
      add_test(NAME paired_viewmodel_record_source_test COMMAND ${CMAKE_COMMAND}
        "-DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>"
        "-DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc"
        "-DABCD_NODE=${ABCD_NODE_EXECUTABLE}"
        "-DABCD_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_viewmodels.mjs"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_viewmodels.cmake)
    endif()
    if(TARGET historical_async_member_sample_test)
    endif()
    add_test(NAME string_literal_js_test COMMAND string_literal_test
      --javascript "${ABCD_NODE_EXECUTABLE}")
  else()
    message(WARNING "Node unavailable: JS source oracle tests not registered")
  endif()
  add_executable(isa_pin_test tests/integration/isa_pin_test.cc)
  target_link_libraries(isa_pin_test PRIVATE cli_test_fixture)
  add_test(NAME isa_pin_test COMMAND isa_pin_test "${CMAKE_COMMAND}"
    "${CMAKE_CURRENT_SOURCE_DIR}" "${ABCD_ISA_ROOT}" "${Ruby_EXECUTABLE}")

  add_executable(control_transfer_test tests/unit/abc/control_transfer_test.cc)
  target_link_libraries(control_transfer_test PRIVATE abcd_abc)
  add_test(NAME control_transfer_test COMMAND control_transfer_test)
  add_executable(register_access_test tests/unit/abc/register_access_test.cc)
  target_link_libraries(register_access_test PRIVATE abcd_abc)
  add_test(NAME register_access_test COMMAND register_access_test)

  add_executable(normal_flow_test tests/unit/analysis/normal_flow_test.cc)
  target_link_libraries(normal_flow_test PRIVATE abcd_analysis)
  add_test(NAME normal_flow_test COMMAND normal_flow_test)
  add_executable(binding_liveness_test tests/unit/analysis/binding_liveness_test.cc)
  target_link_libraries(binding_liveness_test PRIVATE abcd_analysis)
  add_test(NAME binding_liveness_test COMMAND binding_liveness_test)
  add_executable(register_effect_test tests/unit/analysis/register_effect_test.cc)
  target_link_libraries(register_effect_test PRIVATE abcd_analysis)
  add_test(NAME register_effect_test COMMAND register_effect_test)
  add_executable(register_uses_test tests/unit/analysis/register_uses_test.cc)
  target_link_libraries(register_uses_test PRIVATE abcd_analysis)
  add_test(NAME register_uses_test COMMAND register_uses_test)
  add_executable(register_ssa_test tests/unit/analysis/register_ssa_test.cc tests/support/analysis/ssa_paths.cc)
  target_include_directories(register_ssa_test PRIVATE tests/support)
  target_link_libraries(register_ssa_test PRIVATE abcd_analysis)
  add_test(NAME register_ssa_test COMMAND register_ssa_test)
  add_executable(derived_activation_test tests/unit/analysis/derived_activation_test.cc)
  target_include_directories(derived_activation_test PRIVATE src/analysis)
  target_link_libraries(derived_activation_test PRIVATE abcd_analysis)
  add_test(NAME derived_activation_test COMMAND derived_activation_test)
  add_executable(register_value_flow_test tests/unit/analysis/register_value_flow_test.cc tests/support/analysis/value_flow_oracle.cc tests/support/analysis/value_flow_scaling.cc)
  target_include_directories(register_value_flow_test PRIVATE tests/support)
  target_link_libraries(register_value_flow_test PRIVATE abcd_analysis)
  add_test(NAME register_value_flow_test COMMAND register_value_flow_test)

  add_executable(quotient_value_test tests/unit/analysis/quotient_value_test.cc)
  target_include_directories(quotient_value_test PRIVATE tests/support)
  target_link_libraries(quotient_value_test PRIVATE abcd_source)
  add_test(NAME quotient_value_test COMMAND quotient_value_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME quotient_values_source_test COMMAND numeric_runtime_test quotient
      $<TARGET_FILE:quotient_value_test> "${ABCD_NODE_EXECUTABLE}")
  endif()
  add_executable(phi_placement_test tests/unit/analysis/phi_placement_test.cc)
  target_link_libraries(phi_placement_test PRIVATE abcd_analysis)
  add_test(NAME phi_placement_test COMMAND phi_placement_test)
  add_executable(dominators_test tests/unit/analysis/dominators_test.cc)
  target_link_libraries(dominators_test PRIVATE abcd_analysis)
  add_test(NAME dominators_test COMMAND dominators_test)
  add_executable(scalar_test tests/unit/analysis/scalar_test.cc)
  target_link_libraries(scalar_test PRIVATE abcd_analysis)
  add_test(NAME scalar_test COMMAND scalar_test)
  add_executable(constant_object_test tests/unit/analysis/constant_object_test.cc)
  target_link_libraries(constant_object_test PRIVATE abcd_analysis)
  add_test(NAME constant_object_test COMMAND constant_object_test)
  add_executable(await_throw_mode_test tests/unit/analysis/await_throw_mode_test.cc)
  target_link_libraries(await_throw_mode_test PRIVATE abcd_analysis)
  target_include_directories(await_throw_mode_test PRIVATE tests/support)
  add_test(NAME await_throw_mode_test COMMAND await_throw_mode_test)
  add_executable(dynamic_async_owner_test tests/unit/analysis/dynamic_async_owner_test.cc)
  target_link_libraries(dynamic_async_owner_test PRIVATE abcd_analysis)
  target_include_directories(dynamic_async_owner_test PRIVATE src tests/support)
  add_test(NAME dynamic_async_owner_test COMMAND dynamic_async_owner_test)
  add_executable(dynamic_async_family_test tests/unit/source/dynamic_async_family_test.cc)
  target_include_directories(dynamic_async_family_test PRIVATE src/source tests/support)
  target_link_libraries(dynamic_async_family_test PRIVATE abcd_source)
  add_test(NAME dynamic_async_family_test COMMAND dynamic_async_family_test)
  add_executable(dynamic_method_test tests/unit/source/dynamic_method_test.cc)
  target_include_directories(dynamic_method_test PRIVATE src/source tests/support)
  target_link_libraries(dynamic_method_test PRIVATE abcd_source)
  add_test(NAME dynamic_method_test COMMAND dynamic_method_test)
  add_executable(dynamic_entry_literal_test tests/unit/source/dynamic_entry_literal_test.cc)
  target_include_directories(dynamic_entry_literal_test PRIVATE src/source tests/support)
  target_link_libraries(dynamic_entry_literal_test PRIVATE abcd_source)
  add_test(NAME dynamic_entry_literal_test COMMAND dynamic_entry_literal_test)
  add_executable(async_semantics_test tests/unit/analysis/async_semantics_test.cc)
  target_link_libraries(async_semantics_test PRIVATE abcd_analysis)
  target_include_directories(async_semantics_test PRIVATE tests/support)
  add_test(NAME async_semantics_test COMMAND async_semantics_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME exception_throw_domain_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_throw_domain.mjs $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/exception_throw_domain)
  endif()
  add_executable(exception_throw_domain_test tests/unit/analysis/exception_throw_domain_test.cc)
  target_link_libraries(exception_throw_domain_test PRIVATE abcd_analysis abcd_corpus)
  target_include_directories(exception_throw_domain_test PRIVATE tests/support)
  add_abc_profiles(exception_throw_domain exception_throw_domain_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/exception_throw_domain/close@ABC_SUFFIX@.abc)
  add_executable(exception_arguments_test tests/unit/analysis/exception_arguments_test.cc)
  target_link_libraries(exception_arguments_test PRIVATE abcd_analysis)
  target_include_directories(exception_arguments_test PRIVATE tests/support)
  add_test(NAME exception_arguments_test COMMAND exception_arguments_test)
  add_executable(decision_guard_test tests/unit/source/decision_guard_test.cc)
  target_link_libraries(decision_guard_test PRIVATE abcd_source)
  target_include_directories(decision_guard_test PRIVATE tests/support)
  add_test(NAME decision_guard_test COMMAND decision_guard_test)
  if(ABCD_NODE_EXECUTABLE)
    add_test(NAME selection_consumers_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selection_consumers.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/selection_consumers)
    add_test(NAME retained_call_selection_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_call_selection.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/retained_call_selection)
    add_test(NAME string_defaults_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/string_defaults.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/string_defaults)
    add_test(NAME decision_guards_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_guards.mjs
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_guards)
  endif()
  add_executable(guarded_reference_arms_test tests/unit/source/guarded_reference_arms_test.cc)
  target_link_libraries(guarded_reference_arms_test PRIVATE abcd_source)
  target_include_directories(guarded_reference_arms_test PRIVATE tests/support)
  add_test(NAME guarded_reference_arms_test COMMAND guarded_reference_arms_test)
  add_executable(guarded_store_test tests/unit/source/guarded_store_test.cc)
  target_link_libraries(guarded_store_test PRIVATE abcd_source)
  target_include_directories(guarded_store_test PRIVATE tests/support)
  add_abc_profiles(guarded_store guarded_store_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_stores/@ABC_PROFILE@stores.abc")
  add_executable(guarded_call_test tests/unit/source/guarded_call_test.cc)
  target_link_libraries(guarded_call_test PRIVATE abcd_source abcd_json)
  target_include_directories(guarded_call_test PRIVATE tests/support)
  add_test(NAME guarded_call_test COMMAND guarded_call_test)

  add_executable(phased_guarded_reads_test tests/unit/source/phased_guarded_reads_test.cc)
  target_link_libraries(phased_guarded_reads_test PRIVATE abcd_source)
  target_include_directories(phased_guarded_reads_test PRIVATE tests/support)
  add_test(NAME phased_guarded_reads_test COMMAND phased_guarded_reads_test)
  add_executable(guarded_reads_test tests/unit/analysis/guarded_reads_test.cc)
  target_link_libraries(guarded_reads_test PRIVATE abcd_analysis)
  target_include_directories(guarded_reads_test PRIVATE tests/support)
  add_test(NAME guarded_reads_test COMMAND guarded_reads_test)
  add_executable(phased_value_flow_test tests/unit/analysis/phased_value_flow_test.cc)
  target_link_libraries(phased_value_flow_test PRIVATE abcd_analysis)
  target_include_directories(phased_value_flow_test PRIVATE tests/support)
  add_test(NAME phased_value_flow_test COMMAND phased_value_flow_test)
  add_executable(phased_value_import_test tests/unit/analysis/phased_value_import_test.cc)
  target_link_libraries(phased_value_import_test PRIVATE abcd_analysis)
  target_include_directories(phased_value_import_test PRIVATE tests/support)
  add_test(NAME phased_value_import_test COMMAND phased_value_import_test)
  add_executable(throw_value_test tests/unit/analysis/throw_value_test.cc)
  target_link_libraries(throw_value_test PRIVATE abcd_analysis)
  target_include_directories(throw_value_test PRIVATE tests/support)
  add_test(NAME throw_value_test COMMAND throw_value_test)
  add_executable(iterator_test tests/unit/analysis/iterator_test.cc)
  target_link_libraries(iterator_test PRIVATE abcd_analysis)
  add_test(NAME iterator_test COMMAND iterator_test)
  add_executable(iter_result_test tests/unit/analysis/iter_result_test.cc)
  target_include_directories(iter_result_test PRIVATE tests/support)
  target_link_libraries(iter_result_test PRIVATE abcd_source)
  add_test(NAME iter_result_test COMMAND iter_result_test)
  if(ABCD_NODE_EXECUTABLE)
  endif()
  add_executable(private_property_test tests/unit/analysis/private_property_test.cc)
  target_link_libraries(private_property_test PRIVATE abcd_analysis)
  add_test(NAME private_property_test COMMAND private_property_test)
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
    if(ABCD_NODE_EXECUTABLE)
    endif()
  endif()
  if(EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/push-kit-sample-code-clientdemo-arkts/widgets.abc")
    if(ABCD_NODE_EXECUTABLE)
    endif()
  endif()

  add_executable(exception_dispatch_test tests/unit/analysis/exception_dispatch_test.cc)
  target_link_libraries(exception_dispatch_test PRIVATE abcd_analysis)
  add_test(NAME exception_dispatch_test COMMAND exception_dispatch_test)

  add_executable(byte_reader_test tests/unit/abc/byte_reader_test.cc)
  target_link_libraries(byte_reader_test PRIVATE abcd_abc)
  add_test(NAME byte_reader_test COMMAND byte_reader_test)

  add_executable(header_test tests/unit/abc/header_test.cc)
  target_link_libraries(header_test PRIVATE abcd_abc)
  add_test(NAME header_test COMMAND header_test)

  add_executable(metadata_index_test tests/unit/abc/metadata_index_test.cc)
  target_link_libraries(metadata_index_test PRIVATE abcd_abc)
  add_test(NAME metadata_index_test COMMAND metadata_index_test)

  add_executable(pool_reference_test tests/unit/abc/pool_reference_test.cc)
  target_link_libraries(pool_reference_test PRIVATE abcd_abc)
  add_test(NAME pool_reference_test COMMAND pool_reference_test)

  add_executable(string_entity_test tests/unit/abc/string_entity_test.cc)
  target_link_libraries(string_entity_test PRIVATE abcd_abc)
  add_test(NAME string_entity_test COMMAND string_entity_test)

  add_executable(literal_array_test tests/unit/abc/literal_array_test.cc)
  target_link_libraries(literal_array_test PRIVATE abcd_abc)
  add_test(NAME literal_array_test COMMAND literal_array_test)

  add_executable(module_info_test tests/unit/abc/module_info_test.cc)
  target_link_libraries(module_info_test PRIVATE abcd_abc)
  add_test(NAME module_info_test COMMAND module_info_test)

  add_executable(record_attributes_test tests/unit/abc/record_attributes_test.cc)
  target_link_libraries(record_attributes_test PRIVATE abcd_abc)
  add_test(NAME record_attributes_test COMMAND record_attributes_test)

  add_executable(method_body_test tests/unit/abc/method_body_test.cc)
  target_link_libraries(method_body_test PRIVATE abcd_abc)
  add_test(NAME method_body_test COMMAND method_body_test)

  add_executable(instruction_test tests/unit/abc/instruction_test.cc)
  target_link_libraries(instruction_test PRIVATE abcd_abc)
  add_dependencies(instruction_test abcd_isa_generated)
  add_test(NAME instruction_test COMMAND instruction_test)

  add_executable(abc_file_test tests/unit/corpus/abc_file_test.cc)
  target_link_libraries(abc_file_test PRIVATE abcd_corpus)
  add_test(NAME abc_file_test COMMAND abc_file_test)

  add_executable(detect_test tests/unit/corpus/detect_test.cc)
  target_link_libraries(detect_test PRIVATE abcd_corpus ZLIB::ZLIB)
  add_test(NAME detect_test COMMAND detect_test)

  add_executable(manifest_test tests/unit/corpus/manifest_test.cc)
  target_link_libraries(manifest_test PRIVATE abcd_corpus)
  add_test(NAME manifest_test COMMAND manifest_test)

  add_executable(scan_test tests/unit/corpus/scan_test.cc)
  target_link_libraries(scan_test PRIVATE abcd_corpus ZLIB::ZLIB)
  add_test(NAME scan_test COMMAND scan_test)

  if(TARGET abc_scan)
    add_test(NAME structure_cli_test COMMAND ${CMAKE_COMMAND}
      -DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>
      -DABCD_FIXTURE=$<TARGET_FILE:index_fixture>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/structure_cli.cmake)
    if(ABCD_NODE_EXECUTABLE AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc")
      add_test(NAME structure_source_cli_test COMMAND ${CMAKE_COMMAND}
        -DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>
        -DABCD_FIXTURE=$<TARGET_FILE:index_fixture>
        -DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc
        -DABCD_NODE=${ABCD_NODE_EXECUTABLE}
        -DABCD_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_program_sample.mjs
        -DABCD_STATIC_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_fields_sample.mjs
        -DABCD_ROUTES_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_constants_sample.mjs
        -DABCD_BACKUP_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/entry_backup_ability.mjs
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/structure_source_cli.cmake)
      add_test(NAME record_isolation_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_isolation.mjs
        $<TARGET_FILE:abc_structure> ${ABCD_PAIRED_CORPUS_ROOT}/Immersive/modules.abc)
    endif()
    if(ABCD_NODE_EXECUTABLE)
      add_cli_profiles(super_read_cli ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/super_read.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/super_read $<TARGET_FILE:abc_semantic>)
      if(EXISTS "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_close_reentry_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_close_reentry.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME close_reentry_guard_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/close_reentry_guard.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        set_tests_properties(close_reentry_guard_source_test PROPERTIES TIMEOUT 600)
        add_test(NAME single_pass_continuations_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/single_pass_continuations.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME member_snapshot_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/member_snapshot_operands.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME literal_spread_effect_order_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_spread_effect_order.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME object_spread_selected_fields_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/object_spread_selected_fields.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME cross_block_capture_tdz_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/cross_block_capture_tdz.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME composed_earlier_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/composed_earlier_arguments.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME lexical_close_reentry_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lexical_close_reentry.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          --semantic $<TARGET_FILE:abc_semantic>)
        set(renewed_frame_oracle)
        if(TARGET ark_previewer_oracle)
          set(renewed_frame_oracle $<TARGET_FILE:ark_previewer_oracle>)
        endif()
        add_test(NAME renewed_frame_join_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/renewed_frame_join.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${renewed_frame_oracle})
        add_test(NAME phased_selection_edge_copies_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_selection_edge_copies.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME generator_formals_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_formals.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        if(EXISTS "${ABCD_SDK_MERGER}")
          add_test(NAME phased_try_entry_selection_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_try_entry_selection.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_MERGER}"
            "${CMAKE_CURRENT_BINARY_DIR}")
        endif()
        if(EXISTS "${ABCD_SDK_DISASM}")
          add_test(NAME async_branch_relocation_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_branch_relocation.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}"
            "${CMAKE_CURRENT_BINARY_DIR}")
          add_test(NAME async_generator_initial_resume_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_initial_resume.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}"
            $<TARGET_FILE_DIR:abc_structure>)
          add_test(NAME async_generator_delegate_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_delegate.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}"
            $<TARGET_FILE_DIR:abc_structure>
            $<TARGET_FILE:loop_closure_file_test>)
          add_test(NAME conditional_computed_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_computed_literal.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}"
            "${CMAKE_CURRENT_BINARY_DIR}")
          add_test(NAME ark_class_literal_names_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ark_class_literal_names.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}")
          add_test(NAME try_nested_exits_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/try_nested_exits.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}")
          add_test(NAME for_of_close_reentry_bytecode_test COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_close_reentry.mjs
            $<TARGET_FILE:abc_structure>
            "${ABCD_SDK_COMPILER}"
            "${ABCD_SDK_DISASM}"
            $<TARGET_FILE:close_completion_probe>)
        endif()
        add_test(NAME retained_computed_literal_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_computed_literal.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME forwarded_selection_argument_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/forwarded_selection_argument.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME retained_literal_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_literal_snapshot.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME linear_member_argument_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/linear_member_argument.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME selected_argument_write_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_argument_write.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME argument_snapshot_owner_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/argument_snapshot_owner.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME for_of_close_liveout_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_close_liveout.mjs
          $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_close_continuation_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_close_continuation.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME exception_snapshot_binding_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/exception_snapshot_binding.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME for_of_forwarded_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_forwarded_snapshot.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_forwarded_catch_state_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_forwarded_catch_state.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME for_of_literal_close_snapshots_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_literal_close_snapshots.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          $<TARGET_FILE_DIR:abc_structure>)
        add_test(NAME for_of_entry_operands_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_entry_operands.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          $<TARGET_FILE_DIR:abc_structure>)
        add_test(NAME for_of_catch_arm_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_catch_arm.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_caught_continue_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_caught_continue.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME forwarded_ordinary_catch_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/forwarded_ordinary_catch.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME nested_catch_tail_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_catch_tail.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME for_of_native_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_native_snapshot.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_class_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_class_snapshot.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_in_exception_snapshot_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_in_exception_snapshots.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_close_exception_edges_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_close_exception_edges.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME for_of_lexical_exits_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_of_lexical_exits.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME nested_phi_copy_arms_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_phi_copy_arms.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          $<TARGET_FILE_DIR:abc_structure>)
        add_test(NAME nested_phi_argument_scope_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_phi_argument_scope.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME nested_member_update_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_member_update.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME member_update_literal_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/member_update_literal_arguments.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME member_update_argument_prefixes_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/member_update_argument_prefixes.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME scoped_predicate_references_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/scoped_predicate_references.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          $<TARGET_FILE_DIR:abc_structure>)
        add_test(NAME short_circuit_reference_prefix_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/short_circuit_reference_prefix.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          $<TARGET_FILE:abc_semantic>)
        add_test(NAME nested_sealed_call_replay_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_sealed_call_replay.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME completed_reference_prefix_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/completed_reference_prefix.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME initialized_receiver_argument_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/initialized_receiver_argument.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME concurrent_iterator_return_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/concurrent_iterator_return.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME numeric_enum_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/numeric_enum.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME receiver_spelling_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/receiver_spelling.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME nested_checked_argument_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_checked_argument.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME retained_computed_field_inputs_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_computed_field_inputs.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME switch_suffix_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_suffix_reference.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME switch_dispatch_copies_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_dispatch_copies.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME later_literal_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/later_literal_arguments.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME selected_predicate_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selected_predicate_reference.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME later_argument_composition_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/later_argument_composition.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          $<TARGET_FILE_DIR:abc_structure>)
        add_test(NAME staged_initializer_selections_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_initializer_selections.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME staged_field_eager_arms_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_field_eager_arms.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}"
          ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME local_super_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/local_super.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME derived_super_property_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_super_property.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME derived_async_capture_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derived_async_capture.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
        add_test(NAME async_await_continuations_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_await_continuations.mjs
          $<TARGET_FILE:abc_structure>
          "${ABCD_SDK_COMPILER}")
      endif()
      add_cli_profiles(indexed_define_cli ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/indexed_define.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/indexed_define $<TARGET_FILE:abc_semantic>)
      add_test(NAME property_delete_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/property_delete.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/property_delete $<TARGET_FILE:abc_semantic>)
      add_test(NAME assignment_arguments_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_arguments.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/assignment_arguments $<TARGET_FILE:abc_semantic>
        "${ABCD_SDK_COMPILER}")
      add_test(NAME call_references_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/call_references.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/call_references)
      add_test(NAME constructor_forwarding_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_forwarding.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/constructor_forwarding)
      add_test(NAME raw_generator_entry_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/raw_generator_entry.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/raw_generator_entry)
      add_cli_profiles(language_source_cli ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/language_source.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/language_source)
      set(ABCD_LANGUAGE_SOURCE_SAMPLE "${ABCD_APP_SAMPLES}/harmonysample/projects/DocsSample/Media/Audio/AudioRoutingManagerSampleJS/artifacts/entry/default/default/modules/modules.abc")
      if(EXISTS "${ABCD_LANGUAGE_SOURCE_SAMPLE}")
        add_test(NAME language_source_corpus_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/language_source_corpus.mjs
          $<TARGET_FILE:abc_structure> ${ABCD_LANGUAGE_SOURCE_SAMPLE})
      endif()
      add_test(NAME switch_fallthrough_record_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_fallthrough_record.mjs
        $<TARGET_FILE:abc_structure> "${ABCD_APP_SAMPLES}")
      add_test(NAME switch_fallthrough_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_fallthrough.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/switch_fallthrough)
      add_test(NAME switch_default_edges_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_default_edges.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/switch_default_edges)
      add_test(NAME generator_entry_constants_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_entry_constants.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/generator_entry_constants)
      add_test(NAME generator_state_reuse_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_state_reuse.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/generator_state_reuse)
      add_test(NAME generator_delegate_catch_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_delegate_catch.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/generator_delegate_catch)
      add_test(NAME switch_loop_exit_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_loop_exit.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/switch_loop_exit)
      add_test(NAME shared_follow_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_follow.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/shared_follow)
      foreach(scenario IN ITEMS loopRoutes taggedLoops iteratorFinally whenCallback iterationCapture)
        foreach(optimization IN ITEMS 0 1 2)
          set(test_name "shared_continuation_${scenario}_O${optimization}_test")
          add_test(NAME ${test_name} COMMAND ${ABCD_NODE_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_continuation_matrix.mjs
            $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/shared_continuation
            ${scenario} ${optimization})
          set_tests_properties(${test_name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
        endforeach()
      endforeach()
      set(arkui_sample "${CMAKE_CURRENT_SOURCE_DIR}/samples/abc_with_code/pasteboard")
      if(EXISTS "${arkui_sample}/modules.abc" AND
         EXISTS "${arkui_sample}/pasteboard_src/src/main/ets/pages/ProgressBar.ts")
        add_test(NAME shared_continuation_arkui_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_continuation_arkui.mjs
          $<TARGET_FILE:abc_structure> "${arkui_sample}/modules.abc"
          "${arkui_sample}/pasteboard_src/src/main/ets/pages/ProgressBar.ts")
        set_tests_properties(shared_continuation_arkui_test PROPERTIES TIMEOUT 60)
      endif()
      add_test(NAME switch_optional_record_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_optional_record.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR})
      add_test(NAME switch_optional_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/switch_optional.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/switch_optional)
      add_test(NAME shared_terminal_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_terminal.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/shared_terminal)
      add_test(NAME terminal_regions_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/terminal_regions.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/terminal_regions)
      add_test(NAME decision_continuations_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_continuations.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_continuations)
      add_test(NAME guarded_reference_arms_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_reference_arms.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_reference_arms)
      add_test(NAME guarded_stores_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_stores.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_stores)
      add_test(NAME guarded_reference_transports_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_reference_transports.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_reference_transports)
      add_test(NAME guarded_calls_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_calls.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_calls)
      add_test(NAME phased_guarded_captures_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/phased_guarded_captures.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/phased_guarded_captures)
      add_test(NAME guarded_captures_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_captures.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/guarded_captures)
      add_test(NAME literal_field_forests_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/literal_field_forests.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/literal_field_forests)
      add_test(NAME captured_this_loop_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/captured_this_loop.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/captured_this_loop)
      add_test(NAME capture_scope_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/capture_scope.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/capture_scope)
      add_test(NAME capture_activation_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/capture_activation.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/capture_activation)
      add_test(NAME class_deferred_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_deferred.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_deferred)
    endif()
    if(ABCD_NODE_EXECUTABLE AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc" AND
       EXISTS "${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc")
      add_test(NAME record_constructor_source_test COMMAND ${CMAKE_COMMAND}
        -DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>
        -DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc
        -DABCD_NODE=${ABCD_NODE_EXECUTABLE}
        -DABCD_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_constructor.mjs
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/record_constructor.cmake)
      add_test(NAME capability_cli_test COMMAND ${CMAKE_COMMAND}
        -DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>
        -DABCD_CAPABILITY=$<TARGET_FILE:abc_capability>
        -DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/capability_cli.cmake)
      add_test(NAME historical_record_source_test COMMAND ${CMAKE_COMMAND}
        -DABCD_STRUCTURE=$<TARGET_FILE:abc_structure>
        -DABCD_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/pasteboard/modules.abc
        -DABCD_UNSUPPORTED_SAMPLE=${ABCD_PAIRED_CORPUS_ROOT}/MultiCommunityApplication/modules.abc
        -DABCD_NODE=${ABCD_NODE_EXECUTABLE}
        -DABCD_ORACLE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/historical_common_constants.mjs
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/historical_record_source.cmake)
    endif()
    add_executable(analysis_cli_test tests/integration/analysis_cli_test.cc)
    target_link_libraries(analysis_cli_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(analysis_cli_test index_fixture abc_scan)
    foreach(stage creations environments frames modules dominators references)
      add_dependencies(analysis_cli_test abc_${stage})
      add_test(NAME ${stage}_cli_test COMMAND analysis_cli_test ${stage}
        $<TARGET_FILE:index_fixture> $<TARGET_FILE:abc_scan> $<TARGET_FILE:abc_${stage}>)
    endforeach()
    add_executable(scan_cli_test tests/integration/scan_cli_test.cc)
    target_link_libraries(scan_cli_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(scan_cli_test abc_scan)
    add_test(NAME scan_cli_test COMMAND scan_cli_test $<TARGET_FILE:abc_scan>
      $<BOOL:${ABCD_RESOURCE_DIAGNOSTICS}>)
    add_executable(record_failure_json_test tests/unit/tools/record_failure_json_test.cc
      tools/record_failure_json.cc)
    target_include_directories(record_failure_json_test PRIVATE tools)
    target_link_libraries(record_failure_json_test PRIVATE abcd_source abcd_json)
    add_test(NAME record_failure_json_test COMMAND record_failure_json_test)
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME for_in_evaluation_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/for_in_evaluation.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${ABCD_APP_SAMPLES}/harmonysample/projects/DocsSample/ArkTS/NodeAPI/NodeAPIClassicUseCases/NodeAPILoadModuleWithInfo/artifacts/entry/default/default/modules/modules.abc)
    endif()
    add_executable(internal_value_test tests/unit/source/internal_value_test.cc tools/record_failure_json.cc)
    target_include_directories(internal_value_test PRIVATE tests/support)
    target_link_libraries(internal_value_test PRIVATE abcd_source abcd_json)
    add_test(NAME internal_value_test COMMAND internal_value_test)
    add_executable(class_omissions_test tests/unit/source/class_omissions_test.cc tools/record_failure_json.cc)
    target_link_libraries(class_omissions_test PRIVATE abcd_source abcd_json)
    add_test(NAME class_omissions_test COMMAND class_omissions_test)
    add_test(NAME method_timeout_export_test COMMAND class_omissions_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_class_accessors/classes-default.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_compound_call/default.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_deferred/late.abc)
    add_test(NAME method_timeout_export_o1_test COMMAND class_omissions_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_class_accessors/classes-o1.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/phased_compound_call/O1.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/class_deferred/late-O1.abc)
    add_executable(sendable_class_test tests/unit/source/sendable_class_test.cc)
    target_link_libraries(sendable_class_test PRIVATE abcd_source)
    add_abc_profiles(sendable_class sendable_class_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_source/@ABC_PROFILE@closed.abc)
    if(ABCD_NODE_EXECUTABLE AND EXISTS "${ABCD_SDK_COMPILER}")
      add_abc_profiles(sendable_type_reference_cli ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_type_reference.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_type_reference/@ABC_PROFILE@chain.abc
        $<TARGET_FILE:sendable_roundtrip_probe>)
      add_test(NAME sendable_legacy_locals_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_legacy_locals.mjs
        $<TARGET_FILE:abc_structure>
        "${ABCD_SDK_COMPILER}"
        $<TARGET_FILE:sendable_module_probe>)
    endif()
    add_executable(sendable_module_probe tests/unit/source/sendable_module_probe.cc)
    target_link_libraries(sendable_module_probe PRIVATE abcd_source abcd_json)
    add_executable(sendable_module_reads_test tests/unit/source/sendable_module_reads_test.cc)
    target_include_directories(sendable_module_reads_test PRIVATE tests/support)
    target_link_libraries(sendable_module_reads_test PRIVATE abcd_source)
    add_test(NAME sendable_module_reads_test COMMAND sendable_module_reads_test)
    add_executable(sendable_modules_test tests/unit/source/sendable_modules_test.cc)
    target_link_libraries(sendable_modules_test PRIVATE abcd_source)
    add_abc_profiles(sendable_modules sendable_modules_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_modules/@ABC_PROFILE@cache.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_modules/@ABC_PROFILE@shared.abc)
    if(ABCD_NODE_EXECUTABLE)
    add_abc_profiles(sendable_modules_cli ${ABCD_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_modules.mjs
      $<TARGET_FILE:abc_structure>
      "${ABCD_ES2ABC}"
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_modules/@ABC_PROFILE@cache.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_modules/@ABC_PROFILE@shared.abc
      $<TARGET_FILE:sendable_module_probe> $<TARGET_FILE:sendable_modules_test> $<TARGET_FILE:abc_semantic>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_modules)
    endif()
    add_executable(sendable_roundtrip_probe tests/unit/source/sendable_roundtrip_probe.cc)
    target_link_libraries(sendable_roundtrip_probe PRIVATE abcd_source abcd_json)
    add_executable(incomplete_json_test tests/integration/incomplete_json_test.cc)
    target_link_libraries(incomplete_json_test PRIVATE cli_test_fixture abcd_json ZLIB::ZLIB)
    add_dependencies(incomplete_json_test abc_structure)
    add_test(NAME incomplete_json_test COMMAND ${CMAKE_COMMAND} -E env ABCD_DEBUG_ARTIFACTS=0
      $<TARGET_FILE:incomplete_json_test> $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/super_stores/key-default.abc)
    add_executable(sendable_union_test tests/integration/sendable_union_test.cc)
    target_link_libraries(sendable_union_test PRIVATE cli_test_fixture abcd_json ZLIB::ZLIB)
    add_dependencies(sendable_union_test abc_structure sendable_roundtrip_probe)
    set(sendable_union_compiler)
    if(EXISTS "${ABCD_SDK_COMPILER}")
      set(sendable_union_compiler "${ABCD_SDK_COMPILER}")
    endif()
    add_abc_profiles(sendable_union sendable_union_test
      $<TARGET_FILE:abc_structure> $<TARGET_FILE:sendable_roundtrip_probe>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_type_reference/@ABC_PROFILE@chain.abc
      ${sendable_union_compiler})
    add_executable(sendable_metadata_probe tests/unit/source/sendable_metadata_probe.cc)
    target_link_libraries(sendable_metadata_probe PRIVATE abcd_source abcd_json)
    add_executable(sendable_metadata_test tests/unit/source/sendable_metadata_test.cc tools/record_failure_json.cc)
    target_link_libraries(sendable_metadata_test PRIVATE abcd_source abcd_json)
    add_abc_profiles(sendable_metadata sendable_metadata_test
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_metadata/@ABC_PROFILE@classes.abc
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_metadata/@ABC_PROFILE@shared.abc)
    add_executable(concurrent_failure_test tests/unit/source/concurrent_failure_test.cc tools/record_failure_json.cc)
    target_link_libraries(concurrent_failure_test PRIVATE abcd_source abcd_json)
    add_test(NAME concurrent_failure_test COMMAND concurrent_failure_test)
    add_executable(async_failure_test tests/unit/source/async_failure_test.cc tools/record_failure_json.cc)
    target_link_libraries(async_failure_test PRIVATE abcd_source abcd_json)
    add_test(NAME async_failure_test COMMAND async_failure_test)
    add_executable(family_creation_failure_test tests/unit/source/family_creation_failure_test.cc tools/record_failure_json.cc)
    target_link_libraries(family_creation_failure_test PRIVATE abcd_source abcd_json)
    add_test(NAME family_creation_failure_test COMMAND family_creation_failure_test)
    add_executable(tree_failure_test tests/unit/source/tree_failure_test.cc tools/record_failure_json.cc)
    target_link_libraries(tree_failure_test PRIVATE abcd_source abcd_json)
    add_test(NAME tree_failure_test COMMAND tree_failure_test)
    if(ABCD_NODE_EXECUTABLE)
      add_test(NAME await_catch_flow_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/await_catch_flow.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic> $<TARGET_FILE:await_catch_flow_probe>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/await_catch_flow/flow.abc)
      add_test(NAME cell_parameter_defaults_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/cell_parameter_defaults.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/cell_parameter_defaults/defaults.abc)
      add_test(NAME descendant_class_refusals_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/descendant_class_refusals.mjs
        $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes)
      add_test(NAME descendant_classes_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/descendant_classes.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes/closed.abc)
      add_test(NAME creator_classes_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/creator_classes.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/creator_classes/member.abc)
      set(ABCD_CONCURRENT_COMPILER "${ABCD_SDK_COMPILER}")
      if(EXISTS "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME shared_lazy_modules_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_lazy_modules.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}" "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME generator_resume_join_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_resume_join.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME generator_return_capture_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_return_capture.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME generator_default_captures_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_default_captures.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME generator_yield_reference_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generator_yield_reference.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME retained_module_paths_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/retained_module_paths.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME patch_module_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/patch_module.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME object_proto_members_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/object_proto_members.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME staged_indexed_object_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/staged_indexed_object.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME allocation_catch_scope_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/allocation_catch_scope.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME guarded_cleanup_capture_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/guarded_cleanup_capture.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME class_static_closure_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_static_closure.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME nested_class_capture_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nested_class_capture.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME concurrent_async_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/concurrent_async.mjs
          $<TARGET_FILE:abc_structure> $<TARGET_FILE:concurrent_roundtrip_probe>
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/concurrent_async "${ABCD_CONCURRENT_COMPILER}" $<TARGET_FILE:abc_semantic>)
        add_test(NAME concurrent_functions_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/concurrent_functions.mjs
          $<TARGET_FILE:abc_structure> $<TARGET_FILE:concurrent_roundtrip_probe>
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/concurrent_functions "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME concurrent_class_methods_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/concurrent_class_methods.mjs
          $<TARGET_FILE:abc_structure> $<TARGET_FILE:concurrent_roundtrip_probe>
          "${ABCD_CONCURRENT_COMPILER}")
      endif()
      if(EXISTS "${ABCD_CONCURRENT_COMPILER}")
        add_abc_profiles(sendable_source_cli ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_source.mjs
          $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_COMPILER}"
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/sendable_source/@ABC_PROFILE@closed.abc
          $<TARGET_FILE:sendable_roundtrip_probe> $<TARGET_FILE:sendable_class_test>
          $<TARGET_FILE:sendable_metadata_probe>)
      endif()
      if(EXISTS "${ABCD_CONCURRENT_INPUT}" AND EXISTS "${ABCD_CONCURRENT_COMPILER}")
        add_test(NAME sendable_metadata_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sendable_metadata.mjs
          $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic> $<TARGET_FILE:sendable_metadata_test>
          "${ABCD_CONCURRENT_COMPILER}" "${ABCD_CONCURRENT_INPUT}" $<TARGET_FILE:sendable_metadata_probe>)
      endif()
      if(EXISTS "${ABCD_CONCURRENT_INPUT}")
        add_test(NAME concurrent_metadata_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/concurrent_metadata.mjs
          $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure> "${ABCD_CONCURRENT_INPUT}"
          $<TARGET_FILE:concurrent_roundtrip_probe> "${ABCD_CONCURRENT_COMPILER}")
      endif()
      add_test(NAME async_failure_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_failure.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${ABCD_APP_SAMPLES}/harmonysample/projects)
      add_test(NAME family_creation_failure_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/family_creation_failure.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${ABCD_APP_SAMPLES}/harmonysample/projects)
      add_test(NAME cyclic_cells_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/cyclic_cells.mjs
        $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/cyclic_cells)
      add_test(NAME class_omissions_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/class_omissions.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${ABCD_APP_SAMPLES}/harmonysample/projects)
      add_test(NAME evaluation_input_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/evaluation_input.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR})
      add_test(NAME evaluation_failure_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/evaluation_failure.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${ABCD_APP_SAMPLES}/harmonysample/projects)
      add_test(NAME tree_print_output_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tree_print_output.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_guards/guards.abc
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_guards/guards-O1.abc
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/approximate_import/import-O1.abc
        "${ABCD_CONCURRENT_COMPILER}")
      add_test(NAME shared_terminal_record_cli_test COMMAND ${ABCD_NODE_EXECUTABLE} --expose-internals
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_terminal_record.mjs
        $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR})
      add_test(NAME tree_failure_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tree_failure.mjs
        $<TARGET_FILE:abc_semantic> $<TARGET_FILE:abc_structure>
        ${ABCD_APP_SAMPLES}/harmonysample/projects)
    endif()
    add_executable(export_directory_test tests/unit/tools/export_directory_test.cc)
    target_include_directories(export_directory_test PRIVATE tools)
    target_compile_features(export_directory_test PRIVATE cxx_std_20)
    add_test(NAME export_directory_test COMMAND export_directory_test)
    add_executable(input_dispatch_test tests/unit/tools/input_dispatch_test.cc tools/native_export.cc)
    target_include_directories(input_dispatch_test PRIVATE tools)
    target_link_libraries(input_dispatch_test PRIVATE abcd_file abcd_native abcd_json)
    add_test(NAME input_dispatch_test COMMAND input_dispatch_test)
    add_executable(record_pipeline_test tests/unit/tools/record_pipeline_test.cc tools/cpu_policy.cc tools/record_pipeline.cc)
    target_include_directories(record_pipeline_test PRIVATE tools include)
    target_compile_features(record_pipeline_test PRIVATE cxx_std_20)
    target_link_libraries(record_pipeline_test PRIVATE Threads::Threads)
    add_test(NAME record_pipeline_test COMMAND record_pipeline_test)
    set_tests_properties(record_pipeline_test PROPERTIES TIMEOUT 20)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
      add_test(NAME native_arm64_coverage_test COMMAND ${Python3_EXECUTABLE}
        -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/arm64_coverage_test.py)
      add_test(NAME native_arm64_versions_test COMMAND ${Python3_EXECUTABLE}
        -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/version_profiles.py $<TARGET_FILE:native_arm64_test>)
      set_tests_properties(native_arm64_versions_test PROPERTIES SKIP_RETURN_CODE 77)
      add_test(NAME native_elf_cli_test COMMAND ${Python3_EXECUTABLE}
        -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/elf_cli.py
        $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
      add_test(NAME native_memory_execution_test COMMAND ${Python3_EXECUTABLE}
        -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/memory_execution.py
        $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
      add_test(NAME native_call_execution_test COMMAND ${Python3_EXECUTABLE}
        -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/call_execution.py
        $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
      add_test(NAME native_vector_execution_test COMMAND ${Python3_EXECUTABLE}
        -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/native/vector_execution.py
        $<TARGET_FILE:abc_structure> ${CMAKE_CXX_COMPILER})
      set_tests_properties(native_elf_cli_test native_memory_execution_test native_call_execution_test
        native_vector_execution_test
        PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    add_executable(abcd_cli_test tests/integration/abcd_cli_test.cc)
    target_link_libraries(abcd_cli_test PRIVATE cli_test_fixture abcd_json ZLIB::ZLIB Threads::Threads)
    if(MINGW)
      target_link_options(abcd_cli_test PRIVATE -municode)
    endif()
    add_dependencies(abcd_cli_test abc_structure)
    add_test(NAME abcd_cli_test COMMAND abcd_cli_test
      $<TARGET_FILE:abc_structure>
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/isa/completion_ports/ports-O0.abc
      ${ABCD_RESOURCE_DIAGNOSTICS})
    add_executable(process_limit_test tests/unit/tools/process_limit_test.cc)
    target_include_directories(process_limit_test PRIVATE tools)
    target_link_libraries(process_limit_test PRIVATE abcd_process)
    add_test(NAME process_limit_test COMMAND process_limit_test)
    add_executable(index_fixture tests/integration/index_fixture.cc)
    target_link_libraries(index_fixture PRIVATE abcd_abc ZLIB::ZLIB)
    add_executable(index_cli_test tests/integration/index_cli_test.cc)
    target_link_libraries(index_cli_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(index_cli_test index_fixture abc_scan abc_index)
    add_test(NAME index_cli_test COMMAND index_cli_test $<TARGET_FILE:index_fixture>
      $<TARGET_FILE:abc_scan> $<TARGET_FILE:abc_index> ${ABCD_RESOURCE_DIAGNOSTICS})
    add_executable(decode_flow_cli_test tests/integration/decode_flow_cli_test.cc)
    target_link_libraries(decode_flow_cli_test PRIVATE cli_test_fixture abcd_json)
    add_dependencies(decode_flow_cli_test index_fixture abc_scan abc_decode abc_flow abc_exceptions)
    foreach(stage decode flow exceptions)
      add_test(NAME ${stage}_cli_test COMMAND decode_flow_cli_test ${stage}
        $<TARGET_FILE:index_fixture> $<TARGET_FILE:abc_scan> $<TARGET_FILE:abc_${stage}>)
    endforeach()
  endif()
endif()

include(tests/support/source/regression.cmake)

if(BUILD_TESTING)
  add_executable(decision_edge_copies_test tests/unit/source/decision_edge_copies_test.cc)
  target_link_libraries(decision_edge_copies_test PRIVATE abcd_source)
  add_test(NAME decision_edge_copies_test COMMAND decision_edge_copies_test)
endif()
if(BUILD_TESTING AND ABCD_NODE_EXECUTABLE)
  add_test(NAME decision_edge_copies_cli_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decision_edge_copies.mjs
    $<TARGET_FILE:abc_structure> $<TARGET_FILE:abc_semantic>
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/decision_edge_copies)
endif()

target_sources(abcd_source PRIVATE src/source/native_arguments.cc)
if(BUILD_TESTING)
  add_executable(native_arguments_test tests/unit/source/native_arguments_test.cc)
  target_link_libraries(native_arguments_test PRIVATE abcd_source)
  add_test(NAME native_arguments_test COMMAND native_arguments_test)
endif()
if(BUILD_TESTING AND ABCD_NODE_EXECUTABLE)
  add_test(NAME native_arguments_source_test COMMAND ${ABCD_NODE_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/native_arguments.mjs
    $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/native_arguments)
endif()
if(BUILD_TESTING AND ABCD_BUILD_TOOLS AND Python3_Interpreter_FOUND AND
    EXISTS "${ABCD_SDK_COMPILER}")
  add_test(NAME native_arguments_roundtrip_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/native_arguments_roundtrip.py
    $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixtures/native_arguments
    ${CMAKE_CURRENT_BINARY_DIR}/native-arguments-roundtrip --temporary)
endif()
if(BUILD_TESTING AND ABCD_NODE_EXECUTABLE)
  add_test(NAME native_arguments_records_source_test COMMAND ${ABCD_NODE_EXECUTABLE} --experimental-vm-modules
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/native_arguments_records.mjs
    $<TARGET_FILE:abc_structure> ${CMAKE_CURRENT_SOURCE_DIR})
endif()

if(BUILD_TESTING)
  add_executable(template_construction_test tests/unit/source/template_construction_test.cc)
  target_link_libraries(template_construction_test PRIVATE abcd_source)
  add_test(NAME template_construction_test COMMAND template_construction_test)
  add_test(NAME template_construction_scale_test COMMAND template_construction_test)
endif()

if(BUILD_TESTING AND ABCD_BUILD_TOOLS)
  foreach(export_test IN ITEMS record_pipeline_export_test source_export_modes_test)
    add_executable(${export_test} tests/integration/${export_test}.cc)
    target_link_libraries(${export_test} PRIVATE cli_test_fixture abcd_json)
    add_dependencies(${export_test} abc_structure)
    add_test(NAME ${export_test} COMMAND ${export_test}
      $<TARGET_FILE:abc_structure> "${script_compiler}")
    set_tests_properties(${export_test} PROPERTIES SKIP_RETURN_CODE 77)
  endforeach()
endif()

# Evidence-oriented regression harnesses consume manifest and source maps.
if(BUILD_TESTING)
  # Local cases use the same tools, test environment and timeouts. Only
  # include a suite explicitly configured by the developer, never input data.
  if(ABCD_LOCAL_TEST_SUITE)
    include("${ABCD_LOCAL_TEST_SUITE}")
  endif()
  abcd_test_environment()
  get_property(abcd_regression_tests DIRECTORY PROPERTY TESTS)
  if(abcd_regression_tests)
    set_property(TEST ${abcd_regression_tests} APPEND PROPERTY ENVIRONMENT "ABCD_DEBUG_ARTIFACTS=1")
    if(TARGET isa_coverage_probe)
      set(abcd_isa_tests ${abcd_regression_tests})
      list(FILTER abcd_isa_tests INCLUDE REGEX
        "^(isa_|(single_pass|iterator_continuation|environment_renewal)_scale_test$)")
      if(abcd_isa_tests)
        set_property(TEST ${abcd_isa_tests} APPEND PROPERTY ENVIRONMENT
          "ABCD_ISA_BUILD=${CMAKE_CURRENT_BINARY_DIR}"
          "ABCD_ISA_BIN=$<TARGET_FILE_DIR:isa_coverage_probe>")
      endif()
    endif()
  endif()
endif()
