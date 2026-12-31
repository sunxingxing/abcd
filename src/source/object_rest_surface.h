// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_REST_SURFACE_H_
#define ABCD_SOURCE_OBJECT_REST_SURFACE_H_
#include "tree_checks.h"
namespace abcd::source {
struct ObjectRestPlan;
struct EvaluationPlan;
struct OriginalFlow;
// Structural match on an already checked tree. Publication separately
// proves that the temporary has no other reads, writes or captures.
struct DiscardedRestDefault {
  SymbolId target;
  ExprId test, fallback;
};
std::optional<DiscardedRestDefault> MatchDiscardedRestDefault(const FunctionTree&, const IfStmt&);
struct ObjectRestDefaultSurface {
  StmtId statement;
  ExprId raw_assignment, fallback;
  bool operator==(const ObjectRestDefaultSurface&) const = default;
};
struct ObjectRestCellStore {
  // The declarative write follows this field's selection at its original slot.
  // Keep its source occurrence when the transport assignment disappears.
  StmtId statement;
  ExprId assignment;
  SymbolId target;
  bool operator==(const ObjectRestCellStore&) const = default;
};
struct ObjectRestSurfaceField {
  StmtId statement; ExprId expression; SymbolId target;
  ExprId base; MemberKey key;
  std::optional<ObjectRestDefaultSurface> fallback = {};
  std::optional<ObjectRestCellStore> cell_store = {};
  bool split_key = false;
  bool operator==(const ObjectRestSurfaceField&)const=default;
};
struct ObjectRestSurface {
  StmtId statement; ExprId expression; SymbolId target;
  std::vector<ObjectRestSurfaceField> fields;
  ExprId source; ArgumentRange keys;
  bool at_first_read = false;
  bool uses_ark_keys = false;
  [[nodiscard]] StmtId Anchor() const { return at_first_read ? fields.front().statement : statement; }
};
void RetainObjectRests(const analysis::ValueProgram&, const EvaluationPlan&,
    const FunctionTree&, OriginalFlow&);
// Recheck actual syntax against retained original result/operand commits. Every
// recovery projection must preserve these occurrences until a pattern-aware
// recovery owner replaces them; no arbitrary copy carrier is printable.
void VerifyObjectRestSurface(const FunctionTree&,const OriginalFlow&);
}
#endif
