#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""es2abc-compiled fixtures with a Node differential harness each:
api12_forms (--target-api-version=12: ISTRUE, ISFALSE, DEFINEFIELDBYNAME) and
derived_fields (class fields initialized after super() in derived constructors) and
phased_operands (conditional call operands followed by later operands, sibling
selections of one call, in try bodies and async functions) and
optional_member_calls (`o.m?.(...)` keeping receiver o, in every chain form) and
derived_self (self-referencing derived classes; heritage evaluated in the class scope) and
negated_logicals (&&/|| selections whose left test is ISFALSE with the opposite jump) and
default_calls (default parameters that call or construct) and
phased_class_accessors (accessor and static-field classes in phased module entries) and
member_literal_methods (object-literal methods inside class member bodies) and
try_deferred_assign (a try assignment whose final move lies after the protected range) and
phased_receivers (a try-reassigned value used as a method-call receiver) and
phased_namespaces (namespace imports in module entries with a top-level try) and
self_class_arrays (self-referencing classes whose static fields build arrays) and
async_throw_tails (async bodies ending in a throw; promise copies after constant stores) and
async_far_joins (awaits ending one arm of an if/else or switch; resume branch targets the join) and
argument_updates (prefix updates as call arguments whose result is used again) and
derived_selections (conditional call arguments reading `this` after super() in derived constructors) and
literal_arguments (object-literal call arguments whose fields hold nested selections) and
shared_fallbacks (`??` whose constant fallback register is reused after the selection) and
try_short_circuit (short-circuit if/else conditions in a try whose arms both leave the try) and
try_for_of (for-of loops inside a try: back-edge jump after the protected range, nested close catch) and
prelude_lexicals (exported functions reading later exports across a hoisting prelude with lexical stores) and
static_accessors (static/instance accessors after a dead prototype read and the class's own environment store) and
abrupt_prefix (nested ifs whose abrupt inner branches precede a later test sharing the outer false target) and
await_after_catch (awaits reached through a catch handler; the resume-mode constant survives catch entry) and
default_prologue (expression parameter defaults after a method's this-capturing environment prologue) and
catch_exit_jump (try/catch in a for-of body whose catch exit jump lies past the iterator-close range) and
finally_deferred (try/catch/finally whose protected assignments are committed by moves after the try range) and
array_selections (array literal elements that are ??, ?:, || or && selections) and
buffered_array_selections (selections after a buffered array literal's constant prefix, incl. Map entries) and
phased_rest_constructor (derived rest constructors capturing this/new.target, created by a phased module entry) and
super_captured_this (super member reads/calls in methods whose closures capture this) and
undefined_defaults (`x = undefined` defaults of unused formals, kept by es2abc only as a dead comparison) and
try_default_captures (literal defaults of try/async functions whose bodies then read enclosing environments) and
empty_literal_defaults (`= {}` / `= []` parameter defaults) and
phased_empty_defaults (`= {}` / `= []` defaults of try and async functions) and
nested_nullish_arguments (`??` nested in the tested operand of another `??` as a member-call argument) and
phased_nullish_fallbacks (`a ?? b` with an available fallback in try and async functions) and
argument_selection_trees (several selections inside one member-call argument) and
phased_class_self (static initializers reading their class in modules with a user try) and
phased_expression_defaults (non-literal parameter defaults kept in try and async bodies) and
phased_guarded_arguments (checked bindings in arguments before a selection in try functions) and
decision_snapshot_arms (conditions whose nested selection has an already-available operand) and
nested_for_of (for...of directly inside for...of, and close order across both iterators) and
async_for_of_await (for...of loops containing await; iterator close across suspension points) and
try_for_of_spills (for...of inside a try whose handler or later code reads outer values) and
class_self_members (static fields reading the class beside instance fields; members returning method literals) and
nested_conditions (conditions with a `||` holding a computed last arm under `&&`, on either side of `||`) and
try_open_decisions (a short-circuit if ending a try body inside a loop) and
for_of_close_payloads (for...of exits returning a literal or caught value, including exits from a user catch) and
selection_nullish_arguments (`??` whose left operand is a conditional, as call arguments) and
selection_optional_arguments (optional chains on a conditional or short-circuit base, as call arguments) and
phased_plain_call_selections (plain calls holding a selection, as member-call arguments in async functions and try) and
phased_optional_calls (optional member calls `o.cb?.(v)` in async functions and try; default build) and
phased_nullish_selections (`??` over a selection or optional chain, as member-call arguments in async functions; default build) and
phased_guarded_throw_arguments (member calls reading TDZ-checked bindings, thrown inside try and async functions) and
selection_nested_literal_arguments (selections inside nested array literals passed through new/plain calls to member calls) and
phased_optional_chains (two-link optional chains as member-call arguments in async functions and try) and
postfix_update_arguments (postfix `i++` / `i--` as member-call arguments, with the binding read afterwards) and
phased_guarded_selections (optional chains on and after TDZ-checked captured bindings, in try and async) and
await_call_arguments (`await` as member-call arguments, callee read before the suspension, in and outside try) and
spread_receiver_arguments (private array spreads used as member receivers and ordinary call arguments) and
phased_literal_consumers (private conditional object constructions with direct, returned, stored and shared consumers) and
compound_condition_arguments (mixed short-circuit predicates of selected member-call arguments) and
phased_nested_nullish_operands (`e?.stack ?? ""` as an operand of `+` in member-call arguments, in async and try; default build) and
phased_chained_selections (`||` / `&&` chains as member-call arguments in try and async) and
captured_spread_operands (array and call spreads of captured, initialized bindings) and
retained_parameter_defaults (defaults whose tests stay in the body, with `length` kept by the signature).
Each manifest records the exact compiler command and hashes."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from isa_paths import build_dir, tool
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/support/isa'))
from oracle_evidence import sha, record_node
BUILD = build_dir()
SUITES = {'cell_assignment_values': 'cell_assignment_values.mjs',
          'shared_call_arguments': 'shared_call_arguments.mjs',
          'call_literal_arms': 'call_literal_arms.mjs',
          'normal_deferred_scope': 'normal_deferred_scope.mjs',
          'local_catch_snapshot': 'local_catch_snapshot.mjs',
          'selection_catch_snapshot': 'selection_catch_snapshot.mjs',
          'call_catch_snapshot': 'call_catch_snapshot.mjs',
          'multiple_catch_snapshot': 'multiple_catch_snapshot.mjs',
          'number_catch_snapshot': 'number_catch_snapshot.mjs',
          'decision_catch_snapshot': 'decision_catch_snapshot.mjs',
          'await_catch_snapshot': 'await_catch_snapshot.mjs',
          'early_pure_catch': 'early_pure_catch.mjs',
          'selection_member_receiver': 'selection_member_receiver.mjs',
          'predicate_selection_spans': 'predicate_selection_spans.mjs',
          'nested_call_scope': 'nested_call_scope.mjs',
          'static_element_sequence': 'static_element_sequence.mjs',
          'catch_before_finally': 'catch_before_finally.mjs',
          'loop_optional_calls': 'loop_optional_calls.mjs',
          'async_loop_optional_calls': 'loop_optional_calls.mjs',
          'assigned_optional_calls': 'assigned_optional_calls.mjs',
          'local_joint_constructions': 'construction_arm_calls.mjs',
          'construction_arm_calls': 'construction_arm_calls.mjs',
          'phi_literal_arguments': 'phi_literal_arguments.mjs',
          'phi_argument_ancestry': 'phi_argument_ancestry.mjs',
          'scoped_joint_arguments': 'scoped_joint_arguments.mjs',
          'mixed_phased_condition_arguments': 'mixed_phased_condition_arguments.mjs',
          'phased_condition_arguments': 'phased_condition_arguments.mjs',
          'compound_condition_arguments': 'compound_condition_arguments.mjs',
          'phased_literal_consumers': 'phased_literal_consumers.mjs',
          'api12_forms': 'api12_forms.mjs', 'derived_fields': 'derived_fields.mjs',
          'phased_operands': 'phased_operands.mjs', 'optional_member_calls': 'optional_member_calls.mjs',
          'derived_self': 'derived_self.mjs', 'negated_logicals': 'negated_logicals.mjs',
          'default_calls': 'default_calls.mjs', 'phased_class_accessors': 'phased_class_accessors.mjs',
          'member_literal_methods': 'member_literal_methods.mjs', 'try_deferred_assign': 'try_deferred_assign.mjs',
          'phased_receivers': 'phased_receivers.mjs', 'phased_namespaces': 'phased_namespaces.mjs',
          'self_class_arrays': 'self_class_arrays.mjs', 'async_throw_tails': 'async_throw_tails.mjs',
          'async_far_joins': 'async_far_joins.mjs', 'argument_updates': 'argument_updates.mjs',
          'derived_selections': 'derived_selections.mjs', 'literal_arguments': 'literal_arguments.mjs',
          'shared_fallbacks': 'shared_fallbacks.mjs', 'try_short_circuit': 'try_short_circuit.mjs',
          'try_for_of': 'try_for_of.mjs', 'prelude_lexicals': 'prelude_lexicals.mjs',
          'static_accessors': 'static_accessors.mjs', 'abrupt_prefix': 'abrupt_prefix.mjs',
          'await_after_catch': 'await_after_catch.mjs', 'default_prologue': 'default_prologue.mjs',
          'catch_exit_jump': 'catch_exit_jump.mjs', 'finally_deferred': 'finally_deferred.mjs',
          'array_selections': 'array_selections.mjs', 'buffered_array_selections': 'buffered_array_selections.mjs',
          'phased_rest_constructor': 'phased_rest_constructor.mjs', 'super_captured_this': 'super_captured_this.mjs',
          'try_default_captures': 'try_default_captures.mjs',
          'empty_literal_defaults': 'empty_literal_defaults.mjs', 'phased_empty_defaults': 'phased_empty_defaults.mjs',
          'nested_nullish_arguments': 'nested_nullish_arguments.mjs',
          'phased_nullish_fallbacks': 'phased_nullish_fallbacks.mjs',
          'argument_selection_trees': 'argument_selection_trees.mjs',
          'phased_class_self': 'phased_class_self.mjs',
          'phased_expression_defaults': 'phased_expression_defaults.mjs',
          'phased_guarded_arguments': 'phased_guarded_arguments.mjs',
          'decision_snapshot_arms': 'decision_snapshot_arms.mjs',
          'nested_for_of': 'nested_for_of.mjs',
          'phased_chained_selections': 'phased_chained_selections.mjs',
          'captured_spread_operands': 'captured_spread_operands.mjs',
          'retained_parameter_defaults': 'retained_parameter_defaults.mjs',
          'async_for_of_await': 'async_for_of_await.mjs',
          'try_for_of_spills': 'try_for_of_spills.mjs',
          'class_self_members': 'class_self_members.mjs',
          'nested_conditions': 'nested_conditions.mjs',
          'try_open_decisions': 'try_open_decisions.mjs',
          'for_of_close_payloads': 'for_of_close_payloads.mjs',
          'selection_nullish_arguments': 'selection_nullish_arguments.mjs',
          'selection_optional_arguments': 'selection_optional_arguments.mjs',
          'phased_plain_call_selections': 'phased_plain_call_selections.mjs',
          'phased_optional_calls': 'phased_optional_calls.mjs',
          'postfix_update_arguments': 'postfix_update_arguments.mjs',
          'phased_postfix_updates': 'phased_postfix_arguments.mjs',
          'reference_literal_arguments': 'reference_literal_arguments.mjs',
          'reference_expression_arms': 'reference_expression_arms.mjs',
          'optional_argument_programs': 'optional_argument_programs.mjs',
          'exception_demand': 'exception_demand.mjs',
          'static_scope': 'static_scope.mjs',
          'optional_tail': 'optional_tail.mjs',
          'optional_composition': 'optional_composition.mjs',
          'optional_comparison': 'optional_comparison.mjs',
          'reference_construction_forest': 'reference_construction_forest.mjs',
          'phased_initialized_arguments': 'phased_initialized_arguments.mjs',
          'phased_guarded_selections': 'phased_guarded_selections.mjs',
          'await_call_arguments': 'await_call_arguments.mjs',
          'spread_receiver_arguments': 'spread_receiver_arguments.mjs',
          'phased_nested_nullish_operands': 'phased_nested_nullish_operands.mjs',
          'phased_nullish_selections': 'phased_nullish_selections.mjs',
          'phased_guarded_throw_arguments': 'phased_guarded_throw_arguments.mjs',
          'selection_nested_literal_arguments': 'selection_nested_literal_arguments.mjs',
          'phased_optional_chains': 'phased_optional_chains.mjs'}

class CompiledSources(unittest.TestCase):
 def test_phased_shared_call_boundary(self):
  # A shared argument changes the catch snapshot only after its producer
  # succeeds. Both compiler profiles must now recover executable source.
  manifest=json.loads((ROOT/'tests/fixtures/isa/phased_shared_call_results/manifest.json').read_text())
  harness=ROOT/'tests/integration/phased_shared_call_results.mjs'
  with tempfile.TemporaryDirectory() as temporary:
   for i,fixture in enumerate(manifest['fixtures']):
    with self.subTest(fixture=fixture['path']):
     abc,source=ROOT/fixture['path'],ROOT/fixture['source']
     self.assertEqual(sha(abc),fixture['sha256']);self.assertEqual(sha(source),fixture['source_sha256'])
     subprocess.run(['node',harness,source],check=True,capture_output=True)
     out=Path(temporary)/str(i)
     subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source'],check=True,capture_output=True)
     records=[r for r in json.loads((out/'manifest.json').read_text())['records'] if r.get('source_status')!=2]
     self.assertEqual(len(records),1);record=records[0]
     self.assertEqual(record['source_status'],0)
     emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
     observed=json.loads(subprocess.check_output(['node',harness,source,emitted],text=True,timeout=60))
     self.assertTrue(observed['decompiled'])
     record_node(abc,out,source,__file__,observed['cases'],tool(BUILD, "abcd"),dependencies=[harness])

 def test_nested_argument_reference(self):
  self.check_optional_call_fixture('nested_argument_reference')

 def test_phased_nested_optional_call_boundary(self):
  self.check_optional_call_fixture('phased_nested_optional_call')

 def test_phased_guarded_member_argument(self):
  self.check_optional_call_fixture('phased_guarded_member_argument')

 def test_phased_predicate_suffix(self):
  self.check_optional_call_fixture('phased_predicate_suffix')

 def test_nested_literal_predicates(self):
  self.check_optional_call_fixture('nested_literal_predicates')

 def test_retained_array_field_selections(self):
  self.check_optional_call_fixture('retained_array_field_selections')

 def test_forwarded_effect_arms(self):
  self.check_optional_call_fixture('forwarded_effect_arms')

 def test_phased_shared_optional_key_boundary(self):
  self.check_optional_call_fixture('phased_shared_optional_key')

 def test_phased_selection_stage_boundary(self):
  self.check_optional_call_fixture('phased_selection_stage')

 def test_phased_receiver_copy_boundary(self):
  self.check_optional_call_fixture('phased_receiver_copy')

 def test_phased_literal_call_chain_boundary(self):
  self.check_optional_call_fixture('phased_literal_call_chain')

 def test_captured_prefix_arguments(self):
  self.check_optional_call_fixture('captured_prefix_arguments')

 def test_lexical_super(self):
  self.check_optional_call_fixture('lexical_super')

 def test_closed_function_default(self):
  self.check_optional_call_fixture('closed_function_default')

 def test_cell_closure_default(self):
  self.check_optional_call_fixture('cell_closure_default')

 def test_for_in_lazy_key(self):
  self.check_optional_call_fixture('for_in_lazy_key')

 def test_phased_static_accessors(self):
  self.check_optional_call_fixture('phased_static_accessors')

 def test_static_data_initializer(self):
  self.check_optional_call_fixture('static_data_initializer')

 def test_conditional_spread_operand(self):
  self.check_optional_call_fixture('conditional_spread_operand')

 def test_phased_spread_getter(self):
  self.check_optional_call_fixture('phased_spread_getter')

 def test_buffered_object_accessors(self):
  self.check_optional_call_fixture('buffered_object_accessors')

 def test_class_overload_writes(self):
  self.check_optional_call_fixture('class_overload_writes')

 def test_class_prototype_copies(self):
  self.check_optional_call_fixture('class_prototype_copies')

 def test_selected_array_spread(self):
  self.check_optional_call_fixture('selected_array_spread')

 def test_captured_rest(self):
  self.check_optional_call_fixture('captured_rest')

 def test_captured_function_default(self):
  self.check_optional_call_fixture('captured_function_default')

 def test_unguarded_module_literal(self):
  self.check_optional_call_fixture('unguarded_module_literal')

 def test_literal_sibling_selections(self):
  self.check_optional_call_fixture('literal_sibling_selections')

 def test_shared_literal_immediates(self):
  self.check_optional_call_fixture('shared_literal_immediates')

 def test_phased_literal_argument_prefix(self):
  self.check_optional_call_fixture('phased_literal_argument_prefix')

 def test_coercing_nullish_conditional_argument(self):
  self.check_optional_call_fixture('coercing_nullish_conditional_argument')

 def test_normal_nullish_conditional_argument_boundary(self):
  self.check_optional_call_fixture('normal_nullish_conditional_argument')

 def test_scoped_reference_arguments(self):
  self.check_optional_call_fixture('scoped_reference_arguments')

 def test_scoped_selection_consumers(self):
  self.check_optional_call_fixture('scoped_selection_consumers')

 def test_scoped_arm_operands(self):
  self.check_optional_call_fixture('scoped_arm_operands')

 def test_scoped_callee_operands(self):
  self.check_optional_call_fixture('scoped_callee_operands')

 def test_forward_value_regions(self):
  self.check_optional_call_fixture('forward_value_regions')

 def test_selected_nested_array_fields(self):
  self.check_optional_call_fixture('selected_nested_array_fields')

 def test_for_of_enclosing_break(self):
  self.check_optional_call_fixture('for_of_enclosing_break')

 def test_lazy_receiver_guard(self):
  self.check_optional_call_fixture('lazy_receiver_guard')

 def test_phased_earlier_call_argument(self):
  self.check_optional_call_fixture('phased_earlier_call_argument')

 def test_assigned_literal_argument(self):
  self.check_optional_call_fixture('assigned_literal_argument')

 def test_discarded_literal_prefix(self):
  self.check_optional_call_fixture('discarded_literal_prefix')

 def test_staged_literal_span(self):
  self.check_optional_call_fixture('staged_literal_span')

 def test_staged_expression_flow(self):
  self.check_optional_call_fixture('staged_expression_flow')

 def test_conditional_predicate_values(self):
  self.check_optional_call_fixture('conditional_predicate_values')

 def test_discarded_call_arguments(self):
  self.check_optional_call_fixture('discarded_call_arguments')

 def test_staged_indexed_arrays(self):
  self.check_optional_call_fixture('staged_indexed_arrays')

 def test_native_literal_call_prefix(self):
  self.check_optional_call_fixture('native_literal_call_prefix')

 def test_module_guarded_literal_arm(self):
  self.check_optional_call_fixture('module_guarded_literal_arm')

 def test_shared_literal_arms(self):
  self.check_optional_call_fixture('shared_literal_arms')

 def test_nested_construction_selection(self):
  self.check_optional_call_fixture('nested_construction_selection')

 def test_selected_construction_bases(self):
  self.check_optional_call_fixture('selected_construction_bases')

 def test_forward_cell_lifetime(self):
  self.check_optional_call_fixture('forward_cell_lifetime')

 def test_conditional_numeric_fallback_boundary(self):
  self.check_optional_call_fixture('conditional_numeric_fallback')

 def test_nested_arithmetic_argument_boundary(self):
  self.check_optional_call_fixture('nested_arithmetic_argument')

 def test_phased_module_captures(self):
  self.check_optional_call_fixture('phased_module_captures')

 def test_buffered_module_methods(self):
  self.check_optional_call_fixture('buffered_module_methods')

 def test_staged_array_nullish(self):
  self.check_optional_call_fixture('staged_array_nullish')

 def test_phased_array_elements(self):
  self.check_optional_call_fixture('phased_array_elements')

 def test_phased_compound_call(self):
  self.check_optional_call_fixture('phased_compound_call')

 def test_phased_sibling_arguments(self):
  self.check_optional_call_fixture('phased_sibling_arguments')

 def test_phased_nested_call_prefix(self):
  self.check_optional_call_fixture('phased_nested_call_prefix')

 def test_nested_selection_suffix(self):
  self.check_optional_call_fixture('nested_selection_suffix')

 def test_large_default_family(self):
  self.check_optional_call_fixture('large_default_family')

 def test_phased_spread_arguments(self):
  self.check_optional_call_fixture('phased_spread_arguments')

 def test_for_of_conditional_arguments(self):
  self.check_optional_call_fixture('for_of_conditional_arguments')

 def test_retained_conditional_prefix(self):
  self.check_optional_call_fixture('retained_conditional_prefix')

 def test_phased_short_circuit_arguments(self):
  self.check_optional_call_fixture('phased_short_circuit_arguments')

 def test_forwarded_module_iteration(self):
  self.check_optional_call_fixture('forwarded_module_iteration')

 def test_checked_call_suffix(self):
  self.check_optional_call_fixture('checked_call_suffix')

 def test_normal_shared_exit(self):
  self.check_optional_call_fixture('normal_shared_exit')
 def test_abrupt_decision_call(self):
  self.check_optional_call_fixture('abrupt_decision_call')

 def test_optional_result_transport(self):
  self.check_optional_call_fixture('optional_result_transport')

 def test_namespace_reexports(self):
  self.check_optional_call_fixture('namespace_reexports')

 def test_suspending_literals(self):
  self.check_optional_call_fixture('suspending_literals')

 def check_optional_call_fixture(self,name):
  manifest=json.loads((ROOT/'tests/fixtures/isa'/name/'manifest.json').read_text())
  harness=ROOT/'tests/integration'/(name+'.mjs')
  dependencies=[ROOT/item['path'] for item in manifest.get('oracle_dependencies',[])]
  for item in manifest.get('oracle_dependencies',[]):
   self.assertEqual(sha(ROOT/item['path']),item['sha256'])
  with tempfile.TemporaryDirectory() as temporary:
   for i,fixture in enumerate(manifest['fixtures']):
    with self.subTest(fixture=fixture['path']):
     abc,source=ROOT/fixture['path'],ROOT/fixture['source']
     self.assertEqual(sha(abc),fixture['sha256']);self.assertEqual(sha(source),fixture['source_sha256'])
     subprocess.run(['node',harness,source],check=True,capture_output=True)
     for expected in fixture.get('family_roots',[]):
      inspected=subprocess.run([tool(BUILD, "abc_semantic"),abc,str(expected['method']),'--conditional-family'],text=True,capture_output=True)
      self.assertIn(inspected.returncode,(0,1))
      family=json.loads(inspected.stdout)
      self.assertTrue(family['family_prepared'])
      members=family['family_members'];self.assertEqual(len(members),expected['members'])
      root=members[0];self.assertEqual(root['method'],expected['method'])
      self.assertEqual(root['object_descriptor_sites'],expected['sites'])
      self.assertEqual(root['object_descriptor_properties'],expected['properties'])
      self.assertEqual(root['object_descriptor_events'],expected['events'])
      self.assertEqual(root['object_property_events'],expected['property_events'])
      self.assertEqual(root['accessor_objects'],1);self.assertEqual(root['primitive_objects'],0)
      self.assertEqual([edge['captures'] for edge in root['children']],expected['captures'])
      self.assertEqual([''.join(chr(c) for c in child['object_runtime_name_utf16']) for child in members[1:]],expected['names'])
      self.assertEqual([child['object_member_kind'] for child in members[1:]],expected['kinds'])
     out=Path(temporary)/str(i)
     subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source','--debug-artifacts','--workers','8'],check=True,capture_output=True)
     records=[r for r in json.loads((out/'manifest.json').read_text())['records'] if r.get('source_status')!=2]
     self.assertEqual(len(records),1);record=records[0]
     if record['source_status']==3 and 'expected_refusal' in fixture:
      self.assertEqual(record['source_failure'],fixture['expected_refusal'])
      self.assertFalse(record['source_complete']);self.assertNotIn('source',record)
      continue
     self.assertEqual(record['source_status'],0)
     emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
     observed=json.loads(subprocess.check_output(['node',harness,source,emitted],text=True,timeout=60))
     self.assertTrue(observed['decompiled'])
     record_node(abc,out,source,__file__,observed['cases'],tool(BUILD, "abcd"),dependencies=[harness,*dependencies])

 def test_optional_tail_control_boundary(self):
  # Closed forward regions must preserve the saved receiver and argument
  # order. The remaining nested refusals retain a typed boundary assertion.
  manifest=json.loads((ROOT/'tests/fixtures/isa/optional_tail/control-boundaries.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i,fixture in enumerate(manifest['fixtures']):
    with self.subTest(fixture=fixture['path']):
     abc,source=ROOT/fixture['path'],ROOT/fixture['source']
     self.assertEqual(sha(abc),fixture['sha256']);self.assertEqual(sha(source),fixture['source_sha256'])
     out=Path(temporary)/str(i)
     subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source'],check=True,capture_output=True)
     record=next(r for r in json.loads((out/'manifest.json').read_text())['records'] if r['source_status']!=2)
     if record['source_status']==3:
      self.assertFalse(record['source_complete']);self.assertNotIn('source',record)
      expected=fixture.get('expected_print_refusal')
      self.assertIsNotNone(expected)
      self.assertEqual(record['source_causes'],expected['causes'])
      self.assertEqual(record['source_method'],expected['method'])
      self.assertEqual(record['source_printing']['kind'],expected['kind'])
      self.assertEqual(record['source_printing']['site'],expected['site'])
     else:
      self.assertEqual(record['source_status'],0)
      emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
      subprocess.run(['node',ROOT/'tests/integration/optional_tail.mjs',source,emitted],check=True,capture_output=True)

 def test_static_scope_boundary(self):
  # A private value used by a native field needs an initializer representation;
  # publishing separated static blocks is not successful source recovery.
  manifest=json.loads((ROOT/'tests/fixtures/isa/static_scope/scope-boundaries.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i,fixture in enumerate(manifest['fixtures']):
    with self.subTest(fixture=fixture['path']):
     abc,source=ROOT/fixture['path'],ROOT/fixture['source']
     self.assertEqual(sha(abc),fixture['sha256']);self.assertEqual(sha(source),fixture['source_sha256'])
     out=Path(temporary)/str(i)
     subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source'],check=True,capture_output=True)
     record=next(r for r in json.loads((out/'manifest.json').read_text())['records'] if r['source_status']!=2)
     if record['source_status']==3:
      self.assertFalse(record['source_complete']);self.assertNotIn('source',record)
     else:
      self.assertEqual(record['source_status'],0)
      emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
      subprocess.run(['node',ROOT/'tests/integration/static_scope_boundary.mjs',source,emitted],check=True,capture_output=True)

 def test_cyclic_derived_receivers(self):
  self.check_sources({'cyclic_derived_receivers': 'cyclic_derived_receivers.mjs'})

 def test_explicit_super_branches(self):
  self.check_sources({'explicit_super_branches': 'explicit_super_branches.mjs'})

 def test_undefined_defaults(self):
  self.check_sources({'undefined_defaults': 'undefined_defaults.mjs'})

 def test_sources(self):
  self.check_sources(SUITES)

 def check_sources(self, suites):
  with tempfile.TemporaryDirectory() as temporary:
   for suite, harness_name in suites.items():
    manifest = json.loads((ROOT / 'tests/fixtures/isa' / suite / 'manifest.json').read_text())
    harness = ROOT / 'tests/integration' / harness_name
    for i, fixture in enumerate(manifest['fixtures']):
     with self.subTest(fixture=fixture['path']):
      abc, source = ROOT / fixture['path'], ROOT / fixture['source']
      self.assertEqual(sha(abc), fixture['sha256'])
      self.assertEqual(sha(source), fixture['source_sha256'])
      out = Path(temporary) / f'{suite}-{i}'
      subprocess.run([tool(BUILD, "abcd"), abc, out, '--debug-artifacts', '--workers', '8'], check=True, capture_output=True)
      records = [r for r in json.loads((out / 'manifest.json').read_text())['records'] if r.get('source_status') != 2]
      self.assertEqual(len(records), 1)
      self.assertEqual(records[0]['source_status'], 0, records[0].get('source_failure'))
      emitted = out / records[0]['source']
      subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
      observed = json.loads(subprocess.check_output(['node', harness, source, emitted], text=True, timeout=60))
      record_node(abc, out, source, __file__, observed['cases'], tool(BUILD, "abcd"), dependencies=[harness])

if __name__ == '__main__': unittest.main()
