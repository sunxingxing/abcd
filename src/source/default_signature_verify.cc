#include <bit>
#include <new>
#include <stdexcept>

#include "default_signature.h"
#include "default_functions.h"
#include "operand_literal.h"
#include "parameter_expression_tree.h"
#include "tree_checks.h"
#include "tree_flow.h"

namespace abcd::source {
namespace {
using Error = DefaultSignatureError;
void Require(bool condition, Error error) { if (!condition) throw error; }
class SignatureCheck {
 public:
  SignatureCheck(const DefaultBody& body, const FunctionTree& tree, TreeCheckBudget& budget, const DefaultSignatureContext* capture)
      : body_(body), tree_(tree), budget_(budget), capture_(capture) {}
  void Run() {
    if (body_.Expressions()) {
      // Revisions and equal-looking initializer syntax cannot transfer a proof
      // between function occurrences. Bind it to this sealed original owner.
      Require(tree_.parameter_expressions &&
                  body_.CellParameterOriginal().get() ==
                      &tree_.parameter_expressions->Input(), Error::kContext);
      if (capture_ && capture_->constants) VerifyParameterExpressionTree(tree_, budget_, *capture_->constants);
      else VerifyParameterExpressionTree(tree_, budget_);
      return;
    }
    const auto& graph = body_.Graph();
    const bool ordinary = tree_.callable == CallableKind::kMethod ||
        tree_.callable == CallableKind::kFunction || tree_.callable == CallableKind::kArrow;
    // Literal and proved incoming-cell defaults introduce no invocation references.
    // The owner must still prove the strict enclosing source context; this
    // signature check does not authorize a sloppy standalone wrapper.
    const bool constructor = tree_.callable == CallableKind::kBaseConstructor ||
        tree_.callable == CallableKind::kDerivedConstructor;
    // Literal and outer-cell initializers do not read the current receiver.
    // Owner/ABI and incoming capture binding remain separate obligations.
    Require((ordinary || constructor) && tree_.strictness == Strictness::kStrict && !tree_.self,
            Error::kContext);
    std::optional<SymbolId> expected_capture;
    if (const auto* binding = body_.Capture()) {
      Require(capture_ && capture_->evaluation.cells, Error::kContext);
      const auto result = VerifyTreeFlow(graph, capture_->control, capture_->evaluation, tree_, budget_.Remaining());
      const auto* flow = std::get_if<TreeFlow>(&result);
      if (!flow) {
        const auto error = std::get<TreeFlowError>(result);
        if (error == TreeFlowError::kResourceLimit) throw Error::kResourceLimit;
        if (error == TreeFlowError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kContext;
      }
      budget_.Admit(flow->allocated_bytes,1); budget_.Step(flow->work);
      const auto cell = FindCell(capture_->evaluation.cells->cells, binding->storage);
      Require(cell && cell->value < flow->cells.size() && flow->cells[cell->value], Error::kContext);
      expected_capture = flow->cells[cell->value];
      Require(expected_capture->value < tree_.symbols.size() &&
          tree_.symbols[expected_capture->value].kind == BindingKind::kCapture, Error::kContext);
    }
    const auto functions = IndexSignatureFunctions(body_,
        capture_ ? capture_->functions : std::span<const SignatureFunctionBinding>{}, tree_.parameters.size(), budget_);
    std::vector<std::optional<SymbolId>> function_cells;
    std::vector<std::optional<SymbolId>> joint_symbols;
    if(body_.CellParameters()) {
      budget_.Array(joint_symbols,tree_.parameters.size());
      const auto source=body_.VerifyCellParameterSource(budget_.Remaining());
      if(const auto* error=std::get_if<CellParameterDefaultFailure>(&source)) {
        if(error->kind==CellParameterDefaultError::kResourceLimit)throw Error::kResourceLimit;
        if(error->kind==CellParameterDefaultError::kWorkLimit)throw Error::kWorkLimit;
        throw Error::kContext;
      }
      const auto cost=std::get<CellParameterDefaultCost>(source);budget_.Admit(cost.allocated_bytes,1);budget_.Step(cost.work);
      Require(capture_&&capture_->evaluation.cells,Error::kContext);
      auto flow=VerifyTreeFlow(graph,capture_->control,capture_->evaluation,tree_,budget_.Remaining());
      auto* proof=std::get_if<TreeFlow>(&flow);
      if(!proof){const auto error=std::get<TreeFlowError>(flow);throw error==TreeFlowError::kResourceLimit?Error::kResourceLimit:error==TreeFlowError::kWorkLimit?Error::kWorkLimit:Error::kContext;}
      budget_.Admit(proof->allocated_bytes,1);budget_.Step(proof->work);
      for(const auto& item:body_.SignatureCaptures()) {
        budget_.Step(std::bit_width(capture_->evaluation.cells->cells.cells.size())+1);
        const auto cell=FindCell(capture_->evaluation.cells->cells,item.storage);
        Require(item.parameter<joint_symbols.size()&&cell&&cell->value<proof->cells.size()&&proof->cells[cell->value],Error::kContext);
        const auto symbol=*proof->cells[cell->value];
        Require(symbol.value<tree_.symbols.size()&&tree_.symbols[symbol.value].kind==BindingKind::kCapture,Error::kContext);
        Require(tree_.parameters[item.parameter].symbol!=symbol,Error::kContext);
        const auto defaults = body_.CellParameters()->Defaults();
        const auto found = std::lower_bound(defaults.begin(), defaults.end(), item.parameter,
            [&](const auto& entry, auto parameter) { budget_.Step(); return entry.parameter < parameter; });
        Require(found != defaults.end() && found->parameter == item.parameter, Error::kContext);
        const auto& d = *found;
        const auto local=FindCell(capture_->evaluation.cells->cells,AllocatedCell{d.destination.allocation,d.destination.slot});
        Require(local&&local->value<proof->cells.size()&&proof->cells[local->value]&&*proof->cells[local->value]!=symbol,Error::kContext);
        joint_symbols[item.parameter]=symbol;
      }
      if (!functions.empty()) function_cells = std::move(proof->cells);
    }
    std::vector<const DefaultInitializer*> formals;
    std::vector<std::optional<ParameterId>> operations;
    std::vector<std::uint8_t> initializers;
    std::vector<std::uint8_t> moved;
    budget_.Array(formals, tree_.parameters.size());
    budget_.Array(operations, graph.ops.size());
    budget_.Array(initializers, tree_.expressions.size());
    budget_.Array(moved, tree_.origins.size());
    for (const auto& candidate : body_.Signature().Defaults()) {
      budget_.Step();
      Require(candidate.parameter < formals.size() && !formals[candidate.parameter], Error::kParameter);
      formals[candidate.parameter] = &candidate;
    }
    for (std::size_t i = 0; i < tree_.parameters.size(); ++i) {
      budget_.Step();
      const auto& parameter = tree_.parameters[i];
      Require(parameter.initializer.has_value() == (formals[i] != nullptr), Error::kParameter);
      if (!formals[i]) continue;
      Require(!parameter.rest, Error::kParameter);
      const auto id = *parameter.initializer;
      const auto& node = tree_.expressions[id.value]; // Structure verified first.
      const auto* literal = std::get_if<TreeLiteral>(&node.expression);
      if (i < functions.size() && functions[i]) {
        const auto& binding = functions[i]->binding;
        const auto* function = std::get_if<FunctionExpr>(&node.expression);
        Require(function && function->child == binding.child && function->captures.count == binding.captures.size(), Error::kContext);
        for (std::size_t c = 0; c < binding.captures.size(); ++c) {
          budget_.Step(); const auto cell = binding.captures[c];
          Require(cell.value < function_cells.size() && function_cells[cell.value] &&
              tree_.closure_captures[function->captures.first + c] == *function_cells[cell.value], Error::kContext);
        }
      } else if (formals[i]->empty_aggregate) {
        Require(EmptyAggregateKind(node.expression) == formals[i]->empty_aggregate, Error::kLiteral);
      } else if (formals[i]->text) {
        Require(capture_ && capture_->constants && formals[i]->initializer.value < capture_->constants->operations.size(), Error::kLiteral);
        const auto* expected = std::get_if<TextId>(&capture_->constants->operations[formals[i]->initializer.value]);
        const auto* text = literal ? std::get_if<TextId>(literal) : nullptr;
        Require(text && expected && *text == *expected && text->value < tree_.texts.size(), Error::kLiteral);
      } else if(body_.CaptureParameter(static_cast<std::uint32_t>(i))) {
        const auto* symbol=std::get_if<SymbolExpr>(&node.expression);
        Require(symbol&&joint_symbols[i]==symbol->symbol,Error::kContext);
      } else if (body_.Capture() && body_.Capture()->candidate.shape.parameter == i) {
        const auto* symbol = std::get_if<SymbolExpr>(&node.expression);
        Require(symbol && expected_capture == symbol->symbol, Error::kContext);
      } else if (const auto* expected = std::get_if<analysis::SpecialValue>(&formals[i]->fallback);
          expected && (*expected == analysis::SpecialValue::kNaN || *expected == analysis::SpecialValue::kInfinity)) {
        const auto canonical = OperandLiteral(*expected);
        const auto* number = literal ? std::get_if<NumberLiteral>(literal) : nullptr;
        Require(number && number->bits == std::get<NumberLiteral>(*canonical).bits, Error::kLiteral);
      } else Require(literal && SameLiteral(*literal, formals[i]->fallback), Error::kLiteral);
      Require(formals[i]->initializer.value < graph.ops.size() &&
          node.origin.value == graph.ops[formals[i]->initializer.value].origin.value, Error::kOrigin);
      initializers[id.value] = 1;
    }
    for (const auto placement : body_.Signature().Operations()) {
      budget_.Step();
      Require(placement.operation.value < operations.size() && !operations[placement.operation.value], Error::kPlacement);
      operations[placement.operation.value] = ParameterId{placement.parameter};
    }
    Require(tree_.signature.size() == body_.Signature().Operations().size(), Error::kPlacement);
    for (const auto placement : tree_.signature) {
      budget_.Step();
      Require(placement.operation.value < operations.size() &&
          operations[placement.operation.value] == placement.parameter, Error::kPlacement);
      operations[placement.operation.value].reset();
      const auto& op = graph.ops[placement.operation.value];
      Require(op.life == analysis::ValueLife::kRemoved && placement.origin.value == op.origin.value &&
          op.origin.value < graph.origins.size(), Error::kOrigin);
      const auto& input = graph.origins[op.origin.value];
      const auto* site = std::get_if<OriginalSite>(&tree_.origins[placement.origin.value]);
      Require(site && input.disposition == analysis::OriginDisposition::kRetained &&
          site->site == input.site && site->pc == input.pc && site->original == input.original, Error::kOrigin);
      moved[placement.origin.value] = 1;
    }
    // Backward origin DAG edges permit one forward propagation. Never expand
    // every expression's transitive PC set, which can be quadratic or worse.
    for (std::size_t i = 0; i < tree_.origins.size(); ++i) {
      budget_.Step();
      if (const auto* combined = std::get_if<CombinedOrigin>(&tree_.origins[i])) {
        for (std::uint32_t j = 0; j < combined->part_count; ++j) {
          budget_.Step();
          moved[i] |= moved[tree_.origin_parts[combined->first_part + j].value];
        }
      }
    }
    for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
      budget_.Step();
      Require(initializers[i] || !moved[tree_.expressions[i].origin.value], Error::kOrigin);
    }
    for (const auto& statement : tree_.statements) {
      budget_.Step(); Require(!moved[statement.origin.value], Error::kOrigin);
    }
    for (const auto& anchor : tree_.anchors) {
      budget_.Step(); Require(!moved[anchor.origin.value], Error::kOrigin);
    }
  }
 private:
  const DefaultBody& body_;
  const FunctionTree& tree_;
  TreeCheckBudget& budget_;
  const DefaultSignatureContext* capture_;
};
}  // namespace

std::variant<DefaultSignatureProof, DefaultSignatureError> VerifyDefaultSignature(
    const DefaultBody& body, const FunctionTree& tree, analysis::SemanticBudget budget, const DefaultSignatureContext* capture) {
  try {
    Require(body.SignatureCreations().empty() ? (!capture || capture->functions.empty()) : capture != nullptr, Error::kContext);
    Require(tree.value_revision == body.Graph().revision && tree.cfg_revision == body.Graph().cfg_revision,
            Error::kRevision);
    const auto structure = VerifyTreeStructure(tree, budget);
    const auto* valid = std::get_if<TreeStructure>(&structure);
    if (!valid) {
      const auto error = std::get<TreeStructureError>(structure);
      if (error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
      if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
      return Error::kStructure;
    }
    TreeCheckBudget checked(budget);
    checked.Admit(valid->allocated_bytes, 1); checked.Step(valid->work);
    SignatureCheck(body, tree, checked, capture).Run();
    return DefaultSignatureProof{tree.value_revision, tree.cfg_revision, checked.Bytes(), checked.Work()};
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit       ? Error::kWorkLimit
           : error == TreeStructureError::kResourceLimit ? Error::kResourceLimit
                                                         : Error::kContext;
  } catch (Error error) {
    return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source
