// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECOVERY_PROGRESS_H_
#define ABCD_SOURCE_RECOVERY_PROGRESS_H_
#include <memory_resource>
#include "recovery_changes.h"
namespace abcd::source {
// A successful semantic transaction consumes original occurrence obligations
// or joins binding classes. Auxiliary declaration/target rewrites travel with
// that transaction; changing their spelling alone cannot sustain another round.
// This checks algorithm invariants, never selects recoverable input shapes.
class RecoveryProgress {
 public:
  RecoveryProgress(std::size_t expressions, std::size_t statements, std::size_t bindings,
                   std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : expressions_{expressions, memory}, statements_{statements, memory}, literals_{bindings, memory},
        classes_(memory) {}
  [[nodiscard]] std::uint64_t Witnesses() const {return witnesses_;}
  void Accept(std::span<const RecoveryChange> changes,bool grammar) {
    bool progress=false;
    for(const auto& change:changes) {
      const auto absent=[](const RecoveryValue& value){return std::holds_alternative<std::monostate>(value);};
      const auto terminal=[&] {
        RequireTree(absent(change.before)&&!absent(change.after),TreeStructureError::kOwnership);
      };
      switch(change.field) {
        case RecoveryField::kReplacements:
          terminal();Consume(expressions_,std::get<ExprId>(change.site).value,Expression::kReplacement);progress=true;break;
        case RecoveryField::kTransports:
          terminal();Consume(expressions_,std::get<ExprId>(change.site).value,Expression::kTransport);progress=true;break;
        case RecoveryField::kReadLiterals:
          terminal();Consume(expressions_,std::get<ExprId>(change.site).value,Expression::kLiteral);progress=true;break;
        case RecoveryField::kReadSources:
          terminal();Consume(expressions_,std::get<ExprId>(change.site).value,Expression::kRead);progress=true;break;
        case RecoveryField::kLiterals:
          terminal();Consume(literals_,std::get<SymbolId>(change.site).value,Literal::kValue);progress=true;break;
        case RecoveryField::kStatementValues:
          terminal();Consume(statements_,std::get<StmtId>(change.site).value,Statement::kResidual);progress=true;break;
        case RecoveryField::kForwardedValues:
          terminal();Consume(statements_,std::get<StmtId>(change.site).value,Statement::kForwarded);progress=true;break;
        case RecoveryField::kOmissions:
          RequireTree(std::get<std::uint8_t>(change.before)==0&&std::get<std::uint8_t>(change.after)==1,TreeStructureError::kOwnership);
          Consume(statements_,std::get<StmtId>(change.site).value,Statement::kOmission);progress=true;break;
        case RecoveryField::kDeclarations:
          if(absent(change.before)&&!absent(change.after)) {
            // The original assignment becomes a lexical initializer once.
            // Removing that initializer later does not recreate its assignment.
            Consume(expressions_,std::get<BindingInitializer>(change.after).assignment.value,Expression::kInitializer);progress=true;
          }
          break;
        case RecoveryField::kDeclarationCompletions:
          if(absent(change.before)&&!absent(change.after)) {
            Consume(statements_,std::get<StmtId>(change.site).value,Statement::kInitialValue);progress=true;
          }
          break;
        case RecoveryField::kDeclarationValues:
          if(const auto* value=std::get_if<DeclarationValue>(&change.after);value&&!value->target) {
            const auto* previous=std::get_if<DeclarationValue>(&change.before);
            if(!previous||previous->target) {
              Consume(statements_,std::get<StmtId>(change.site).value,Statement::kStore);progress=true;
            }
          }
          break;
        case RecoveryField::kAliases:case RecoveryField::kStorage:
          // Representative compression is not another merge. Rank is a DSU
          // cost bound, not a semantic preference based on numeric binding IDs.
          if(const auto* target=std::get_if<SymbolId>(&change.after))
            progress=Join(std::get<SymbolId>(change.site),*target)||progress;
          break;
        case RecoveryField::kReadBindings:
          // Production read substitution is occurrence-owned. Slot-indexed
          // facts remain an input adapter, never a new scheduling edit.
          throw TreeStructureError::kOwnership;
        case RecoveryField::kLoopDeclarations:
          RequireTree(grammar,TreeStructureError::kOwnership);break;
        case RecoveryField::kDeclarationSites:case RecoveryField::kDeclarationKinds:
        case RecoveryField::kUndefinedStores:break;
      }
    }
    // Grammar is an explicitly sealed finite tail. Require a new witness at each step.
    RequireTree(changes.empty()||grammar||progress,TreeStructureError::kOwnership);
  }
 private:
  enum class Expression {kReplacement,kTransport,kLiteral,kRead,kInitializer};
  enum class Statement {kResidual,kForwarded,kOmission,kInitialValue,kStore};
  enum class Literal {kValue};
  // Methods with no edits of a given kind need no corresponding column.
  // Keep the declared extent even before the first ownership check.
  struct WitnessesBySite {
    std::size_t size;
    std::pmr::vector<std::uint8_t> bits;
    WitnessesBySite(std::size_t count, std::pmr::memory_resource* memory) : size(count), bits(memory) {}
  };
  template<class Kind> void Consume(WitnessesBySite& seen, std::size_t index, Kind kind) {
    const auto bit=std::uint8_t{1}<<static_cast<unsigned>(kind);
    RequireTree(index < seen.size, TreeStructureError::kOwnership);
    if (seen.bits.empty()) seen.bits.resize(seen.size);
    RequireTree(!(seen.bits[index] & bit), TreeStructureError::kOwnership);
    seen.bits[index] |= bit;
    ++witnesses_;
  }
  SymbolId Root(SymbolId symbol) {
    auto root = symbol;
    while (classes_[root.value].parent != root) root = classes_[root.value].parent;
    while (symbol != root) {
      auto& parent = classes_[symbol.value].parent;
      const auto next = parent;
      parent = root;
      symbol = next;
    }
    return root;
  }
  bool Join(SymbolId first,SymbolId second) {
    RequireTree(first.value < literals_.size && second.value < literals_.size, TreeStructureError::kOwnership);
    if (first == second) return false;
    if (classes_.empty()) {
      classes_.reserve(literals_.size);
      for (std::size_t i = 0; i < literals_.size; ++i)
        classes_.push_back({SymbolId{static_cast<std::uint32_t>(i)}, 0});
    }
    auto a = Root(first), b = Root(second);
    if (a == b) return false;
    if (classes_[a.value].rank < classes_[b.value].rank) std::swap(a, b);
    classes_[b.value].parent = a;
    if (classes_[a.value].rank == classes_[b.value].rank) ++classes_[a.value].rank;
    ++witnesses_;
    return true;
  }
  struct BindingClass { SymbolId parent; std::uint8_t rank; };
  WitnessesBySite expressions_, statements_, literals_;
  std::pmr::vector<BindingClass> classes_;
  std::uint64_t witnesses_=0;
};
}
#endif
