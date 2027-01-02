// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/recover.h"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

#include "abcd/graph/unique_phi_origin.h"
#include "abcd/ir/memory_range.h"
#include "frame_sources.h"
#include "member_composition.h"
#include "subobject_layout.h"

namespace abcd::native::detail {
namespace {
using artifact::AddressIndex;
using artifact::AddressMembers;
using artifact::ElementLayout;
using artifact::ParameterLayout;
using ir::MemoryRange;

// The member list is sorted, immutable and already checked for overlap.
// Check the translated endpoints without walking that list at every call.
// Offsets for layout evidence must not wrap even though guest arithmetic can.
bool Fits(const AddressMembers& members, std::int64_t displacement, AddressIndex index) {
  const auto begin = MemoryRange::Shift(displacement, members.front().displacement);
  const auto last = MemoryRange::Shift(displacement, members.back().displacement);
  if (!begin || !last) return false;
  const auto end = MemoryRange::Shift(*last, members.back().bits / 8);
  return end && (!index.width || (*begin >= 0 && std::uint64_t(*end) <= index.Stride()));
}

// A common anchor describes possible uses, even on alternative paths.
// Distinct anchors must be prepared on one straight-line path. In particular
// opposite arms selecting different objects must not create a wider record.
struct CallLayouts {
  std::size_t position = 0, first = 0, last = 0;
  std::vector<ParameterLayout> sources;
  const ElementLayout* inherited = nullptr;
  std::int64_t element_origin = 0;
  std::vector<ParameterLayout> prefixes;
  bool forward_words = true;
  ElementWindows common_children;
  bool element_coordinates = true;
  bool different_terms = false;
  artifact::ElementIndexUses index_uses;

  // Only the array origin and any fixed fields move. Even a translation
  // by a whole stride must not change the element's member coordinates.
  bool Inherit(const artifact::AddressArgument& argument, const ElementLayout& shape,
               const ParameterLayout* initial) {
    const auto base = argument.base;
    const auto delta = argument.displacement;
    const auto origin = MemoryRange::Shift(delta, shape.displacement);
    if (delta < 0 || shape.displacement < 0 || !origin || !shape.stride ||
        !shape.members || shape.members->empty()) return false;
    if (inherited && (element_origin != *origin || inherited->stride != shape.stride))
      return false;
    forward_words &= shape.forward_word_indices;
    if (shape.prefix && (!inherited || inherited->prefix != shape.prefix ||
                         inherited->displacement != shape.displacement))
      prefixes.push_back({base, delta, {}, shape.prefix, true});
    if (!inherited) {
      inherited = &shape;
      common_children = shape.subobjects;
      element_origin = *origin;
      if (initial) {
        // A downstream array already proves independent element selection.
        // Convert earlier position evidence once, without changing any operand.
        if (sources.empty()) sources.push_back(*initial);
        for (auto& run : sources) {
          if (!CompatibleSelection(run.index)) return false;
          run.index = {};
        }
        sources.push_back({base, 0, {}, shape.members, true});
      }
      return true;
    }
    if (common_children &&
        (common_children != shape.subobjects || inherited->members != shape.members))
      common_children = IntersectElementWindows(common_children, *inherited->members, shape);
    if (inherited->members == shape.members ||
        (!sources.empty() && sources.back().members == shape.members)) return true;
    // Only a heterogeneous union needs scratch runs. They all start at
    // byte zero within an element and never enter the position results.
    if (sources.empty()) {
      sources.reserve(2);
      sources.push_back({base, 0, {}, inherited->members, true});
    }
    sources.push_back({base, 0, {}, shape.members, true});
    return true;
  }

  bool CompatibleSelection(AddressIndex index) {
    // A direct selection cannot carry a prefix or prove forward-only indices.
    if (!element_coordinates || element_origin || !index.width ||
        index.Stride() != inherited->stride) return false;
    forward_words = false;
    return true;
  }

  std::optional<ElementLayout> ProjectElements(unsigned base, const ParameterLayout* local) {
    const auto stride = inherited->stride;
    auto members = sources.empty() ? inherited->members : MergeCallMembers(sources, 0);
    if (!members) return {};
    ElementLayout result{base, stride, std::move(members), element_origin, {}, forward_words,
                         index_uses};
    if (common_children)
      result.subobjects = RebaseElementWindows(common_children, *inherited->members, *result.members);
    if (local) {
      if (local->index.width) return {};
      prefixes.push_back(*local);
    }
    if (!prefixes.empty()) {
      result.prefix = prefixes.size() == 1 && !prefixes.front().displacement
                          ? prefixes.front().members : MergeCallMembers(prefixes, 0);
      if (!result.prefix) return {};
    }
    if (!ElementCoordinatesFit(result)) return {};
    return result;
  }

  void Add(const ParameterLayout& initial, std::int64_t anchor, const ParameterLayout& shape,
           AddressIndex index, std::size_t site) {
    last = site;
    different_terms |= initial.index != index;
    auto same = [&](const ParameterLayout& prior) {
      return prior.displacement == anchor && prior.index == index &&
             (prior.members == shape.members || *prior.members == *shape.members);
    };
    if (same(initial) || (!sources.empty() && same(sources.back()))) return;
    if (sources.empty()) {
      sources.reserve(2);
      sources.push_back(initial);
    }
    sources.push_back({initial.base, anchor, index, shape.members, true});
  }

  bool Resolve(const Flow& flow, ParameterLayout& layout,
               std::vector<artifact::ElementLayout>& elements) const {
    if (sources.empty()) return true;
    const bool common = std::ranges::all_of(sources, [&](const auto& source) {
      return source.displacement == layout.displacement;
    });
    if (!common && flow.leaders > 1) {
      // The physical stream is ordered. Inspect only the interval between
      // this base's first and last actual call, including equal repeats.
      for (auto i = first + 1; i <= last; ++i)
        if (flow.graph[i].leader || !flow.graph[i].operation) return false;
    }
    if (different_terms) {
      auto members = MergeElementMembers(sources);
      if (!members) return false;
      elements.push_back({layout.base, layout.index.Stride(), std::move(members), 0, {}, false,
                          index_uses});
      return true;
    }
    const auto anchor = common ? layout.displacement : 0;
    auto members = MergeCallMembers(sources, anchor);
    if (!members) return false;
    layout.displacement = anchor;
    layout.members = std::move(members);
    return true;
  }
};

void Single(std::vector<ParameterLayout>& result, const Flow& flow, ControlLayout& layout,
            unsigned base, std::size_t slot, bool derived) {
  const auto* use = derived ? &layout.address_uses[slot] : nullptr;
  const auto site = use ? use->site : slot;
  const auto& op = *flow.graph[site].operation;
  const auto& access = op.memory;
  if (!layout.NamedBase(op, use) || !op.GeneralData() ||
      (op.op != Op::kLoad && op.op != Op::kStore) || !access.bits ||
      access.pair || access.stack || access.Authenticated() || access.exclusive ||
      access.unprivileged_request || access.non_temporal || access.order != MemoryOrder::kPlain ||
      access.mode == AddressMode::kRuntimeScaled) return;
  const auto term = use ? use->index : AddressIndex{};
  if ((term.width && !layout.NamedIndex(use)) ||
      (!term.width && access.Indexed() && !(use && use->folded_offset))) return;
  const auto offset = op.AccessDisplacement(use ? use->displacement : 0);
  const auto range = MemoryRange::Project(offset, op.TransferSequence());
  if (!range || (term.width && (range->begin < 0 || std::uint64_t(range->end) > term.Stride())))
    return;
  auto members = std::make_shared<AddressMembers>();
  auto uses = op.op == Op::kLoad ? artifact::MemberUses::Read(access.bits, op.bits, access.sign)
                                  : artifact::MemberUses{};
  uses.address = layout.LoadedAddress(site);
  // A proven pointer use gives even a single transfer a field identity.
  // The pointee belongs to its own definition, never to this interval.
  if (uses.address && !term.width && op.op == Op::kLoad && access.bits == 64 &&
      op.PlainFieldTransfer() && !access.Writeback())
    layout.scalar_fields |= 1u << base;
  members->push_back({offset, access.bits, op.op == Op::kLoad, op.op == Op::kStore, uses});
  result.push_back({base, 0, term, std::move(members), false});
}

// The bottom-up union already verified the intervals and index terms.
// Project only the callee's observed extent back into its argument slot.
// A sibling in a hole contributes a possible field type, not an access.
struct MemberWindow {
  std::int64_t origin = 0;
  const AddressMembers* fields = nullptr;

  std::optional<std::size_t> Match(std::int64_t anchor, const artifact::AddressMember& child) const {
    const auto offset = MemoryRange::Shift(anchor, child.displacement);
    if (!offset) return {};
    const auto coordinate = [this](const auto& member) {
      return MemoryRange::Shift(origin, member.displacement);
    };
    const auto position = std::ranges::lower_bound(*fields, offset, {}, coordinate);
    if (position == fields->end() || position->bits != child.bits || coordinate(*position) != offset)
      return {};
    return static_cast<std::size_t>(position - fields->begin());
  }

  enum class Projection { kAbsent, kMembers, kForwardWord };

  Projection Project(const StateCall& call, const artifact::AddressArgument& argument,
                     std::size_t index, std::size_t target,
                     std::vector<artifact::ArgumentLayout>& output) const {
    if (!fields || (call.normal.references & (1u << argument.argument))) return Projection::kAbsent;
    auto record = [&](const auto& shape, bool elements) {
      if (!shape.members || shape.members->empty()) return false;
      const auto anchor = MemoryRange::Shift(argument.displacement, shape.displacement);
      if (!anchor) return false;
      const auto& child = *shape.members;
      std::size_t first = 0, count = child.size();
      if (fields != &child || origin != *anchor) {
        const auto start = Match(*anchor, child.front());
        const auto last = child.size() == 1 ? start : Match(*anchor, child.back());
        if (!start || !last || *last < *start || *last - *start + 1 < child.size()) return false;
        first = *start;
        count = *last - first + 1;
      }
      output.push_back({index, target, shape.displacement, first, count, child.size(), elements,
                        child.front().displacement});
      return true;
    };
    for (const auto& shape : call.parameter_layouts) {
      if (shape.base != argument.argument) continue;
      if (!record(shape, false)) return Projection::kAbsent;
      return shape.index.ForwardWord() ? Projection::kForwardWord : Projection::kMembers;
    }
    for (const auto& shape : call.element_layouts) {
      if (shape.base != argument.argument) continue;
      if (!record(shape, true)) return Projection::kAbsent;
      return shape.forward_word_indices ? Projection::kForwardWord : Projection::kMembers;
    }
    return Projection::kAbsent;
  }
};

// Local names are one-based and can represent a mutable Phi, an extra
// output or a selection. Only an immutable instruction definition may
// describe an address calculation at its original evaluation point.
struct AddressDefinitions {
  const Flow& flow;
  const RegisterRoles& roles;
  ControlLayout& layout;

  const Operation* Producer(std::uint32_t name, std::optional<unsigned> reg) const {
    const auto& bindings = layout.scalars.bindings;
    if (!name || name > bindings.size()) return nullptr;
    const auto& binding = bindings[name - 1];
    if ((!binding.local && !binding.initialize && (reg || binding.destination)) ||
        binding.dead || binding.entry_value ||
        binding.selected || binding.inline_next || (binding.destination && binding.destination != name))
      return nullptr;
    const auto& op = flow.graph[name - 1].operation;
    if (!op || (reg && op->dst != *reg) || !op->GeneralData() || op->flags ||
        op->left_stack || op->right_stack || op->LogicalStackWrite()) return nullptr;
    return &*op;
  }

  // Local pointers and intermediate element addresses share the same
  // whole-word proof. Never follow a reload back to a store. Only the
  // return-value projection supplies a valid ABI result register.
  std::uint32_t Root(std::uint32_t name, unsigned reg) {
    const auto& bindings = layout.scalars.bindings;
    const auto first = name;
    std::uint32_t root = 0;
    while (name && name <= bindings.size()) {
      const auto& binding = bindings[name - 1];
      // A call has no instruction destination or GPR operand width.
      // Its sealed normal result must own a distinct immutable local.
      if (binding.call_result_bits) {
        const auto& call = flow.graph[name - 1].operation;
        if (reg == result_register && binding.call_result_bits == 64 &&
            binding.initialize && binding.destination == name &&
            !binding.discard_result && !binding.dead && !binding.entry_value &&
            !binding.selected && !binding.inline_next && call &&
            call->op == Op::kCall && call->PlainDirectCall())
          root = name;
        break;
      }
      const auto* op = Producer(name, reg);
      if (!op) break;
      if (op->bits != 64 || binding.discard_result) break;
      if (!op->RegisterMove(roles.zero)) {
        root = name;
        break;
      }
      if (op->left_extension.width ||
          !binding.right || binding.right >= name) break;
      if (roots.empty()) roots.resize(bindings.size(), UINT32_MAX);
      if (roots[name - 1] != UINT32_MAX) {
        root = roots[name - 1];
        break;
      }
      reg = op->right;
      name = binding.right;
    }
    // Compress the validated prefix only. Zero caches a failed proof.
    for (auto copy = first; copy != name; copy = bindings[copy - 1].right)
      roots[copy - 1] = root;
    return root;
  }

  // The closed argument fact proves the entry identity. Here we also
  // require that each operand can be rendered from its actual definition.
  bool Input(std::size_t site, std::uint32_t name, unsigned reg, unsigned entry,
             unsigned bits, bool& entry_only) const {
    // A preserved register can supply a second copy after a call. Follow
    // the actual immutable input chain without substituting its root for
    // a reload. Each copy must preserve every bit the address consumes.
    while (name) {
      const auto* op = Producer(name, reg);
      if (!op || op->bits < bits) return false;
      site = name - 1;
      if (op->op == Op::kLoad) {
        entry_only = false;
        return layout.frame.At(site) && op->memory.bits >= bits && !op->memory.pair;
      }
      if (!op->RegisterMove(roles.zero)) return false;
      reg = op->right;
      const auto next = layout.scalars.bindings[site].right;
      if (next >= name) return false;
      name = next;
    }
    return reg == entry && !layout.stateful.Aliases(reg) && layout.stateful.Reads(site, reg);
  }

  // Return the stronger range proof only for an actual positive scaled
  // addition of a zero-extended word. A symbolic modular coefficient or
  // the reload of an already computed address cannot prove this alone.
  using Origin = ArgumentDefinition::Origin;
  bool Arithmetic(const artifact::AddressArgument& argument, std::uint32_t name, unsigned reg,
                  std::optional<Origin>& origin) {
    bool entry_only = true;
    const auto* op = Producer(name, reg);
    if (!op || op->bits != 64 || op->left_extension.width) return false;
    auto& bindings = layout.scalars.bindings;
    ScalarBinding* member = nullptr;
    if (argument.displacement) {
      // The local displacement must be one exact operation. In particular,
      // never use a flattened callee offset or the last of two partial adds.
      const bool subtract = argument.displacement < 0;
      const auto delta = static_cast<std::uint64_t>(argument.displacement);
      if (op->op != (subtract ? Op::kSub : Op::kAdd) || !op->immediate ||
          op->value != (subtract ? 0 - delta : delta)) return false;
      member = &bindings[name - 1];
      if (!argument.index.width) {
        if (Input(name - 1, member->left, op->left, argument.base, 64, entry_only)) {
          member->member_address = true;
          origin = entry_only ? Origin::kEntry : Origin::kReload;
        }
        return false;
      }
      name = Root(member->left, op->left);
      if (!name) return false;
      op = &*flow.graph[name - 1].operation;
      if (op->op == Op::kLoad) {
        // The displacement belongs to this ADD, not to the element
        // saved in the frame. Keep the load as the physical operand.
        if (Reload(argument, name, 0)) {
          member->member_address = true;
          origin = Origin::kReload;
        }
        // A recovered expression does not prove the original index range.
        return false;
      }
    }
    bool entry_base = false;
    if (!op || !Subscript(name, *op, argument.base, argument.index, entry_only, entry_base))
      return false;
    auto& element = bindings[name - 1];
    const auto& term = argument.index;
    const auto base = argument.base;
    const auto& entry = layout.stateful;
    if (entry_base && base < first_subscript.size() &&
        (entry.signature.inputs & entry.roles.addresses & (1u << base)) &&
        entry.signature.ParameterBits(base) == 64) {
      const auto& shapes = layout.element_layouts;
      const auto shape = std::ranges::find(shapes, base, &ElementLayout::base);
      if (shape != shapes.end() && !shape->displacement && shape->stride == term.Stride()) {
        auto& first = first_subscript[base];
        if (!first) first = name;
        else if (first != name) {
          bindings[first - 1].entry_array = base + 1;
          element.entry_array = base + 1;
        }
      }
    }
    element.element_address = true;
    if (member) {
      member->member_address = true;
      origin = entry_only ? Origin::kEntry : Origin::kReload;
    }
    return term.ForwardWord();
  }

  // An indexed transfer and a call argument must agree with the same
  // physical scale, direction and extension. Keep the original operands
  // even when frame analysis proves their entry origins.
  bool Subscript(std::uint32_t name, const Operation& op, unsigned base,
                 const artifact::AddressIndex& term, bool& entry_only, bool& entry_base) const {
    if (!term.width || op.bits != 64 || op.left_extension.width || op.immediate ||
        op.op != (term.Subtract() ? Op::kSub : Op::kAdd) ||
        op.distance >= 64 || term.Stride() != (std::uint64_t{1} << op.distance))
      return false;
    const auto& element = layout.scalars.bindings[name - 1];
    if (!Input(name - 1, element.left, op.left, base, 64, entry_only)) return false;
    entry_base = entry_only;
    if (!Input(name - 1, element.right, op.right, term.input, term.width, entry_only)) return false;
    const auto extension = op.right_extension;
    if (extension.width) {
      if (term.width != extension.width || (term.width < 64 && term.sign != extension.sign)) return false;
    } else {
      if (op.shift != Shift::kLeft || term.sign) return false;
      if (term.width != 64) {
        const auto* word = Producer(element.right, op.right);
        if (term.width != 32 || !word || word->bits != 32) return false;
      }
    }
    return true;
  }

  void DirectElements() {
    auto& bindings = layout.scalars.bindings;
    if (bindings.empty() || layout.indexed_accesses.empty()) return;
    for (const auto& use : layout.address_uses) {
      if (!use.index.width || !use.site || use.site >= bindings.size()) continue;
      const auto& point = flow.graph[use.site];
      const auto& access = *point.operation;
      if (!access.PlainFieldTransfer() || access.memory.mode != AddressMode::kOffset) continue;
      // A named field may omit the physical read from the local plan.
      // Reuse the defining site already proven by register propagation.
      const auto local = bindings[use.site].right;
      // Local bindings retain physical copies. Sealed register SSA has
      // already removed those and may name a different destination.
      const auto name = local ? Root(local, access.left) : use.base_definition;
      if (!name || name > use.site) continue;
      const auto* producer = local ? &*flow.graph[name - 1].operation : Producer(name, std::nullopt);
      if (!producer) continue;
      auto& binding = bindings[name - 1];
      // Entry bases already have their own projection. Do not rename a
      // mutable Phi or retrace a producer shared by several field uses.
      if (!binding.left || binding.element_address ||
          (binding.destination && !binding.initialize)) continue;
      bool entry_only = true, entry_base = false;
      if (Subscript(name, *producer, use.input, use.index, entry_only, entry_base))
        binding.element_address = true;
    }
  }

  using FrameSources = RegisterFacts::FrameSources;
  const FrameSources* paths;
  std::optional<unsigned> result_register{};
  std::vector<std::uint32_t> roots{};
  std::array<std::uint32_t, 8> first_subscript{};
  struct ReachingAddress {
    FrameSources::Origin origin;
    std::int64_t displacement;
  };
  std::vector<ReachingAddress> pending{};
  std::vector<std::uint8_t> expanded{};
  std::vector<std::uint32_t> copies{};
  std::vector<std::uint8_t> traced_copies{};
  std::vector<ArgumentDefinition> members{};

  void Carry(std::uint32_t name, std::int64_t displacement) {
    auto& binding = layout.scalars.bindings[name - 1];
    if (binding.carried_address) return;
    binding.carried_address = true;
    layout.carried_addresses.push_back({name, displacement});
  }

  bool Reload(const artifact::AddressArgument& argument, std::uint32_t name,
              std::int64_t displacement) {
    if (!paths || !layout.frame.At(name - 1)) return false;
    const auto& reloads = paths->reloads;
    auto it = std::ranges::lower_bound(reloads, name - 1, {}, &FrameSources::Reload::site);
    if (it == reloads.end() || it->site != name - 1) return false;
    if (!it->expression) return false;
    const auto& expression = *it->expression;
    if (expression.base != argument.base || expression.displacement != displacement ||
        expression.index != argument.index) return false;
    if (!layout.scalars.bindings[name - 1].carried_address) {
      Carry(name, displacement);
      pending.push_back({it->origin, displacement});
    }
    return true;
  }

  // A call or a reached store supplies the actual data operand. Walk
  // immutable full-width copies only. A mutable name is never a proof
  // even when its current inputs all have the same address expression.
  bool Operand(const artifact::AddressArgument& argument, std::uint32_t name, unsigned reg,
               const MemberWindow* projected = nullptr) {
    bool forward_word = false;
    copies.clear();
    auto& bindings = layout.scalars.bindings;
    for (;;) {
      const auto* op = Producer(name, reg);
      if (!op || op->bits != 64) return false;
      auto& binding = bindings[name - 1];
      if (binding.carried_address) break;
      if (op->RegisterMove(roles.zero)) {
        if (!binding.right) return false;
        // An immutable copy has exactly one producer. Do not chase a
        // failed chain again or accept a cyclic synthetic projection.
        if (traced_copies.empty()) traced_copies.resize(bindings.size());
        if (traced_copies[name - 1]) return false;
        traced_copies[name - 1] = true;
        copies.push_back(name);
        reg = op->right;
        name = binding.right;
        continue;
      }
      if (op->op == Op::kLoad) {
        if (!Reload(argument, name, argument.displacement)) return false;
      } else {
        std::optional<Origin> origin;
        forward_word = Arithmetic(argument, name, reg, origin);
        if (projected && origin) {
          const auto& edge = layout.argument_layouts.back();
          // Check the actual ADD or SUB behind copies. A reload must use
          // its returned value. Match the call operand before any offset
          // applied by the callee, not the final address it reads.
          if (*origin == Origin::kEntry && argument.displacement &&
              !argument.index.width && !argument.indexed && binding.member_address &&
              !binding.left && op->left == argument.base) {
            if (layout.scalar_fields & (1u << argument.base)) {
              if (!projected->origin && projected->fields->size() == 1 &&
                  projected->fields->front().displacement == argument.displacement)
                binding.reuse_field_address = true;
            } else if (argument.displacement > 0 && layout.Field(argument.base, argument.displacement, {})) {
              binding.reuse_field_address = true;
            }
          }
          // Preserve both coordinates. The local instruction produces the call
          // operand, while the callee owns any remaining displacement.
          if (edge.elements && edge.displacement >= 0 && !argument.index.width &&
              binding.member_address && !binding.direct_return) {
            const auto& shapes = layout.element_layouts;
            const auto shape = std::ranges::find(shapes, argument.base, &ElementLayout::base);
            const auto anchor = MemoryRange::Shift(argument.displacement, edge.displacement);
            if (anchor && shape != shapes.end() && shape->displacement == *anchor)
              binding.array_view = 1 + (shape - shapes.begin());
          } else if (!edge.elements && edge.observed_members >= 2) {
            members.push_back({layout.argument_layouts.size() - 1, name - 1, *origin});
          } else if (!edge.elements && !argument.indexed && binding.member_address && !binding.direct_return &&
                     !(layout.complete_fields & (1u << argument.base))) {
            // Project already checked the member's exact offset and width.
            // Include direct accesses so they can veto a conflicting offset.
            const auto width = (*projected->fields)[edge.first_member].bits;
            const auto offset = MemoryRange::Shift(edge.displacement, edge.first_displacement);
            if (offset && !binding.reuse_field_address &&
                (width == 8 || width == 16 || width == 32 || width == 64)) {
              layout.field_bases.push_back({name, width, *offset});
              if (argument.index.width && !edge.displacement && !edge.first_displacement)
                binding.element_field_bits = width;
            }
          }
        }
        if (!binding.member_address && !binding.element_address) return false;
      }
      break;
    }
    for (auto copy : copies) Carry(copy, argument.displacement);
    return forward_word;
  }

  bool Mark(const artifact::AddressArgument& argument, std::uint32_t name, const MemberWindow* projected) {
    // Array and subobject wrappers require forward offsets. Only a
    // scalar view can describe an argument before its incoming base.
    if (argument.displacement < 0) {
      if (!projected || argument.indexed || argument.index.width) return false;
      const auto& edge = layout.argument_layouts.back();
      if (edge.elements || edge.observed_members != 1 ||
          (layout.complete_fields & (1u << argument.base))) return false;
    }
    const bool forward_word = Operand(argument, name, argument.argument, projected);
    // Each row belongs to one settled address expression. Traverse the
    // shared slice once across all uses, never by enumerating CFG paths
    // or by matching other stores with the same slot or numeric offset.
    while (!pending.empty()) {
      const auto [origin, displacement] = pending.back();
      pending.pop_back();
      if (origin.join != UINT32_MAX) {
        if (expanded.empty()) expanded.resize(paths->joins.size());
        if (expanded[origin.join]) continue;
        expanded[origin.join] = true;
        const auto& row = paths->joins[origin.join];
        for (auto input : row.Inputs<FrameSources::Origin>(paths->inputs))
          pending.push_back({input, displacement});
      } else if (origin.definition < layout.scalars.bindings.size() && layout.frame.At(origin.definition)) {
        const auto& store = *flow.graph[origin.definition].operation;
        auto stored = argument;
        stored.displacement = displacement;
        Operand(stored, layout.scalars.bindings[origin.definition].left, store.dst);
      }
    }
    return forward_word;
  }
};
}  // namespace

std::vector<ParameterLayout> ProjectParameterLayouts(
    const Flow& flow, const RegisterFacts& facts, const RegisterRoles& roles, std::uint32_t inputs,
    ControlLayout& layout, const ParameterSites& sites, bool derived, bool distinct_offsets,
    std::span<const artifact::AddressArgument> arguments) {
  std::vector<ParameterLayout> result;
  const auto local = layout.addresses.Registers() & UINT8_MAX;
  std::uint32_t shared = 0;
  if (local) {
    for (const auto& argument : arguments)
      if (argument.base < sites.first.size()) shared |= local & (1u << argument.base);
  }
  // Multiple accesses can establish the uses of a single range, even
  // when the function cannot name a record with disjoint fields.
  const auto candidates = shared | (local & sites.multiple);
  const auto provisional = (distinct_offsets || candidates) && layout.addresses.Registers()
      ? PlanAddressFields(flow.graph, layout, derived, candidates, roles) : 0u;
  for (auto bits = local & sites.seen & ~sites.multiple & ~shared; bits; bits &= bits - 1) {
    const unsigned base = std::countr_zero(bits);
    Single(result, flow, layout, base, sites.first[base], derived);
  }
  // Preserve the relative field coordinates of the callee. An argument's
  // displacement refers to the whole subobject, not its first field.
  std::span<const artifact::AddressField> fields = layout.address_fields;
  while (!fields.empty()) {
    const auto base = fields.front().base;
    const auto count = std::ranges::find_if(fields, [base](const auto& next) {
      return next.base != base;
    }) - fields.begin();
    const auto group = fields.first(count);
    fields = fields.subspan(count);
    if (!(local & layout.complete_fields & (1u << base))) continue;
    auto members = std::make_shared<AddressMembers>();
    members->reserve(group.size());
    for (const auto& item : group)
      members->push_back({item.displacement, item.bits, item.loads != 0, item.stores != 0, item.uses});
    result.push_back({base, 0, group.front().index, std::move(members), false});
  }

  std::uint32_t promoted = 0;
  const auto finish = [&] {
    // A single interval can still be a valid parameter observation.
    // Revoke only its local record projection and physical record sites.
    layout.element_arrays &= ~promoted;
    layout.shared_elements &= layout.element_arrays;
    if (const auto discard = provisional & ~promoted) {
      layout.complete_fields &= ~discard;
      // Repeated physical transfers share the address only. Each load
      // retains its own extension and each store its own fault point.
      // A single local read can also name storage with conflicting
      // signedness across calls. Never count a remote read as a local site.
      std::uint32_t local_cells = 0, local_reads = 0;
      std::erase_if(layout.address_fields, [&](const auto& field) {
        const auto bit = 1u << field.base;
        if (!(discard & bit)) return false;
        if (!field.index.width) {
          if (field.loads + field.stores > 1) local_cells |= bit;
          if (field.loads) local_reads |= bit;
        }
        return true;
      });
      std::erase_if(layout.field_sites, [discard](const auto& site) { return discard & (1u << site.base); });
      if (local_cells || local_reads) {
        for (const auto& shape : result) {
          const auto bit = 1u << shape.base;
          if (shape.displacement || shape.index.width || shape.members->size() != 1) continue;
          const auto uses = shape.members->front().uses;
          if ((local_cells & bit) || ((local_reads & bit) && shape.combined &&
              (uses.sign_to_32 || uses.sign_to_64) && (uses.zero_to_32 || uses.zero_to_64)))
            layout.scalar_fields |= bit;
        }
      }
    }
    if (result.size() > 1) std::ranges::sort(result, {}, &ParameterLayout::base);
    AddressDefinitions{flow, roles, layout, nullptr}.DirectElements();
    return std::move(result);
  };
  if (arguments.empty()) return finish();

  // Both streams follow physical site order. Conflicting observations
  // permanently revoke a projection for that origin, independent of order.
  std::array<CallLayouts, 8> groups{};
  const auto locals = result.size();
  std::uint32_t conflicts = shared & ~layout.complete_fields;
  std::uint32_t inherited = 0;
  auto calls = layout.state_calls;
  for (const auto& argument : arguments) {
    if (argument.base >= groups.size()) continue;
    const auto bit = 1u << argument.base;
    if (conflicts & bit) continue;
    while (!calls.empty() && flow.graph[calls.front().site].Word(calls.front().site) * 4 < argument.offset)
      calls = calls.subspan(1);
    if (calls.empty() ||
        flow.graph[calls.front().site].Word(calls.front().site) * 4 != argument.offset) {
      conflicts |= bit;
      continue;
    }
    const auto& call = calls.front();
    auto& group = groups[argument.base];
    // An unchanged ABI slot or an exact copy can carry a subscript.
    // Arithmetic destroys slot identity but not the element layout.
    auto index_origin = [&](unsigned slot, unsigned width) -> std::optional<unsigned> {
      if (slot >= 32) return {};
      if (call.retained & (1u << slot)) return slot;
      auto from = facts.At(call.site, RegisterFacts::Purpose::kForwardedAddress, slot);
      if (!from && width == 32)
        from = facts.At(call.site, RegisterFacts::Purpose::kForwardedWord, slot);
      if (!from || *from >= 32 || !(inputs & (1u << *from))) return {};
      return static_cast<unsigned>(*from);
    };
    const auto shapes = call.parameter_layouts;
    const auto shape = std::ranges::find(shapes, argument.argument, &ParameterLayout::base);
    if (shape == shapes.end()) {
      const auto elements = call.element_layouts;
      const auto type = std::ranges::find(elements, argument.argument, &ElementLayout::base);
      if (type == elements.end() || argument.index.width || !argument.indexed ||
          (group.position && (shared & bit)) ||
          !group.Inherit(argument, *type, group.position ? &result[group.position - 1] : nullptr))
        conflicts |= bit;
      else {
        inherited |= bit;
        auto forward = [&](std::uint32_t slots, unsigned width, std::uint32_t& mapped) {
          for (; slots; slots &= slots - 1)
            if (auto origin = index_origin(std::countr_zero(slots), width))
              mapped |= 1u << *origin;
        };
        forward(type->index_uses.word, 32, group.index_uses.word);
        forward(type->index_uses.wide, 64, group.index_uses.wide);
      }
      continue;
    }
    if (shape->index.width && argument.index.width) {
      conflicts |= bit;
      continue;
    }
    const auto anchor = MemoryRange::Shift(argument.displacement, shape->displacement);
    auto index = argument.index.width ? argument.index : shape->index;
    if (shape->index.width) {
      // Only a callee consuming the low word can ignore the missing
      // high half of a copy. Replay its own extension at the original width.
      const auto from = index_origin(index.input, index.width);
      if (!from) {
        conflicts |= bit;
        continue;
      }
      index.input = static_cast<std::uint8_t>(*from);
    }
    if (!anchor || !Fits(*shape->members, *anchor, index)) {
      conflicts |= bit;
      continue;
    }
    // A callee can select its own element from the unchanged array base.
    // Its mapped term describes the member coordinates only. Do not
    // move that selection into the caller's actual argument.
    group.element_coordinates &= argument.index.width ||
        (shape->index.width && argument.indexed && !argument.displacement);
    if (index.width)
      (index.width == 32 ? group.index_uses.word : group.index_uses.wide) |= 1u << index.input;
    if (group.inherited) {
      if ((shared & bit) || !group.CompatibleSelection(index)) {
        conflicts |= bit;
        continue;
      }
      if (group.sources.empty())
        group.sources.push_back({argument.base, 0, {}, group.inherited->members, true});
      group.sources.push_back({argument.base, *anchor, {}, shape->members, true});
    } else if (!group.position) {
      result.push_back({argument.base, *anchor, index, shape->members, true});
      group.position = result.size();
      group.first = call.site;
    } else {
      const auto& prior = result[group.position - 1];
      // Local fields still need one exact address. Independent selectors
      // may only share a stride and compatible element-relative members.
      if ((prior.index != index || group.different_terms) &&
          ((shared & bit) || !group.element_coordinates || prior.index.Stride() != index.Stride())) {
        conflicts |= bit;
        continue;
      }
      group.Add(prior, *anchor, *shape, index, call.site);
    }
  }
  // Validate every downstream interval before a local member can promote
  // an otherwise provisional record. No partial layout escapes on conflict.
  std::uint32_t independent = 0;
  for (auto& item : std::span(result).subspan(locals)) {
    const auto bit = 1u << item.base;
    if (conflicts & bit) continue;
    const auto& group = groups[item.base];
    if (group.inherited) independent |= bit;
    else if (!group.Resolve(flow, item, layout.element_layouts)) conflicts |= bit;
    else if (group.different_terms) independent |= bit;
  }
  // Delay publication until the final call has had a chance to revoke
  // the entire base. An overlap cancels only this type, never a real use.
  for (auto bits = inherited & ~conflicts; bits; bits &= bits - 1) {
    const unsigned base = std::countr_zero(bits);
    const auto bit = 1u << base;
    const ParameterLayout* local_fields = nullptr;
    if (shared & bit) {
      auto fields = std::span(result).first(locals);
      auto match = std::ranges::find(fields, base, &ParameterLayout::base);
      if (match == fields.end()) continue;
      local_fields = &*match;
    }
    if (auto element = groups[base].ProjectElements(base, local_fields)) {
      layout.element_layouts.push_back(std::move(*element));
      promoted |= provisional & bit;
    }
  }
  if (layout.element_layouts.size() > 1)
    std::ranges::sort(layout.element_layouts, {}, &artifact::ElementLayout::base);
  if (shared) {
    for (auto& item : std::span(result).first(locals)) {
      const auto bit = 1u << item.base;
      if (!(shared & bit) || ((conflicts | inherited) & bit)) continue;
      const auto position = groups[item.base].position;
      auto members = position ? MergeAddressMembers(item, result[position - 1]) : nullptr;
      if (!members) {
        conflicts |= bit;
        continue;
      }
      item.members = std::move(members);
      item.through_call = item.combined = true;
      // MergeAddressMembers requires exact entry-index identity. A
      // promoted record will own its subscript instead at finalization.
      if (item.index.width && !(sites.multiple & bit))
        layout.shared_elements |= layout.element_arrays & bit;
      if (item.members->size() > 1) promoted |= provisional & bit;
    }
  }
  if (conflicts || shared || independent)
    std::erase_if(result, [conflicts, shared, independent](const auto& item) {
      const auto bit = 1u << item.base;
      return ((conflicts | independent) & bit) || ((shared & bit) && !item.combined);
    });
  return finish();
}

namespace {
using Dereferences = std::span<const artifact::LocalDereference* const>;

// Sorted by field offset. Both an individual load and a shared record must
// prove exactly the same width, extent, alias and use constraints.
AddressMembers CollectPointeeMembers(const auto& rows, std::uint64_t stride) {
  AddressMembers members;
  std::int64_t end = 0;
  for (const auto* use : rows) {
    const auto& item = use->member;
    const auto range = MemberRange(item, 0, use->index);
    if (!range || use->index.Stride() != stride) return {};
    if (!members.empty() && members.back().displacement == range->begin &&
        members.back().bits == item.bits) {
      members.back().Include(item);
    } else if (range->begin < end) {
      return {};
    } else {
      members.push_back(item);
      end = range->end;
    }
  }
  return members;
}

// Resolve each slot origin once. Non-frame pointers keep their individual
// identities. The sorted access and argument streams remain unmodified.
struct PointerRoot {
  const FrameAccess* store;
  std::size_t definition;
};

void CollectReloads(const Flow& flow, const RegisterFacts::FrameSources& paths,
                    const ControlLayout& layout, std::vector<PointerRoot>& roots) {
  graph::UniquePhiOrigin unique(paths.joins, paths.inputs);
  for (const auto& reload : paths.reloads) {
    if (!layout.LoadedAddress(reload.site)) continue;
    const auto* load = layout.frame.At(reload.site);
    if (!load) continue;
    const auto* store = layout.frame.At(unique(reload.origin));
    if (!store || store->range.begin != load->range.begin || store->range.end != load->range.end)
      continue;
    roots.push_back({store, flow.graph[reload.site].Word(reload.site) * 4});
  }
}

// A call-only root needs no synthesized record for one fixed interval.
// Keep the physical definition even for equal values reloaded from one slot.
void PlanCallField(ControlLayout& layout, const artifact::LocalAddressUse& use,
                   const ParameterLayout& shape) {
  if (use.index_offset || shape.index.width || shape.members->size() != 1) return;
  const auto& member = shape.members->front();
  const auto bits = member.bits;
  if (bits != 8 && bits != 16 && bits != 32 && bits != 64) return;
  const auto range = MemberRange(member, shape.displacement, {});
  if (range)
    layout.call_pointees.push_back({use.definition, ControlLayout::CallView::Field{range->begin, bits}});
}

// A callee's slot name has no meaning in its caller. Normalize only
// after proving all arguments belong to this group. Keep the original
// callee tables shared, including their use flags and anchor offsets.
void PlanCallRecord(ControlLayout& layout, std::optional<std::size_t> store,
                    std::vector<std::size_t>& definitions, std::vector<std::size_t>& arguments,
                    AddressMembers members) {
  if (definitions.empty() && arguments.size() == 1) {
    const auto& use = layout.local_address_uses[arguments.front()];
    const auto* shape = std::get_if<ParameterLayout>(&use.layout);
    if (!shape) return;
    if (shape->members->size() == 1) return PlanCallField(layout, use, *shape);
  }
  std::vector<ParameterLayout> runs;
  runs.reserve(arguments.size() + 1);
  if (!members.empty())
    runs.push_back({0, 0, {}, std::make_shared<const AddressMembers>(std::move(members)), false});
  for (const auto index : arguments) {
    const auto& use = layout.local_address_uses[index];
    const auto* shape = std::get_if<ParameterLayout>(&use.layout);
    if (!shape || shape->index.width || use.index_offset) return;
    runs.push_back({0, shape->displacement, {}, shape->members, true});
  }
  // Even a single target can prove a complete record. The merge checks
  // translated intervals and reuses an unchanged immutable member table.
  auto combined = MergeCallMembers(runs, 0);
  if (!combined || combined->empty()) return;
  if (combined->size() == 1) {
    if (!definitions.empty()) return;
    // All participating calls agree on this field. Emit once per definition.
    std::optional<std::size_t> previous;
    for (const auto index : arguments) {
      const auto& use = layout.local_address_uses[index];
      if (previous != use.definition)
        PlanCallField(layout, use, std::get<ParameterLayout>(use.layout));
      previous = use.definition;
    }
    return;
  }
  for (const auto index : arguments)
    definitions.push_back(layout.local_address_uses[index].definition);
  std::ranges::sort(definitions);
  definitions.erase(std::unique(definitions.begin(), definitions.end()), definitions.end());
  if (definitions.size() == 1) store.reset();
  std::ranges::sort(arguments);
  layout.call_pointee_layouts.push_back(
      {std::move(definitions), std::move(arguments), std::move(combined), store});
}

void PlanSharedPointees(const Flow& flow, const RegisterFacts& facts,
                        ControlLayout& layout, Dereferences order,
                        std::span<const std::size_t> by_definition,
                        std::span<const std::size_t> incomplete) {
  std::vector<PointerRoot> roots;
  if (!layout.frame.slots.empty() && facts.frame_sources && facts.frame_sources->reloads.size() > 1)
    CollectReloads(flow, *facts.frame_sources, layout, roots);

  const auto& calls = layout.local_address_uses;
  if (roots.size() < 2 && by_definition.empty()) return;
  // Reloads are already ordered by physical site. Add at most one
  // independent root per distinct non-frame call operand.
  const auto reload_count = roots.size();
  auto definition = [&](std::size_t index) { return calls[index].definition; };
  for (std::size_t i = 0; i < by_definition.size(); ++i) {
    const auto offset = definition(by_definition[i]);
    if (i && definition(by_definition[i - 1]) == offset) continue;
    if (!std::ranges::binary_search(std::span(roots).first(reload_count), offset, {},
                                    &PointerRoot::definition))
      roots.push_back({nullptr, offset});
  }
  std::ranges::sort(roots, {}, [](const PointerRoot& row) {
    return std::pair{row.store ? row.store->site : SIZE_MAX, row.definition};
  });

  std::vector<const artifact::LocalDereference*> fields;
  std::vector<const artifact::PointeeLayout*> elements;
  std::vector<std::size_t> definitions, arguments;
  for (std::size_t first = 0; first < roots.size();) {
    const auto* store = roots[first].store;
    auto next = first + 1;
    if (store)
      while (next < roots.size() && roots[next].store == store) ++next;
    const auto group = std::span(roots).subspan(first, next - first);
    first = next;
    if (group.size() < 2 && by_definition.empty()) continue;
    fields.clear();
    definitions.clear();
    arguments.clear();
    bool independent = false;
    elements.clear();
    bool selected_elements = store && group.size() > 1;
    for (const auto& root : group) {
      const auto args = std::ranges::equal_range(by_definition, root.definition, {}, definition);
      arguments.insert(arguments.end(), args.begin(), args.end());
      const auto uses = std::ranges::equal_range(order, root.definition, {},
          [](const auto* use) { return use->definition; });
      if (uses.empty() && args.empty()) continue;
      const auto local = std::ranges::lower_bound(layout.pointee_layouts, root.definition, {},
                                                   &artifact::PointeeLayout::definition);
      const bool present = local != layout.pointee_layouts.end() && local->definition == root.definition;
      if (selected_elements) {
        selected_elements = present && local->stride &&
            !std::ranges::binary_search(incomplete, root.definition);
        if (selected_elements) elements.push_back(&*local);
      }
      if (uses.empty()) continue;
      independent |= present && !local->ScalarCell();
      fields.insert(fields.end(), uses.begin(), uses.end());
      definitions.push_back(root.definition);
    }
    // Local layouts already contain translated callee fields. Borrow
    // those tables only when every participating use was admitted.
    // Fixed-only calls do not enter the indexed operand stream.
    const bool array = selected_elements && elements.size() > 1 &&
        std::ranges::all_of(arguments, [&](auto i) { return calls[i].index_offset.has_value(); });
    if (!array && !fields.empty())
      std::erase_if(arguments, [&](auto i) { return calls[i].index_offset.has_value(); });
    if (!array && arguments.empty() && (independent || definitions.size() < 2)) continue;
    AddressMembers members;
    const auto stride = array ? elements.front()->stride : 0;
    if (array) {
      const auto index = fields.empty() ? calls[arguments.front()].index : fields.front()->index;
      MemberUnion runs(index, elements.size());
      definitions.clear();
      for (const auto* element : elements) {
        if (element->stride != stride || !runs.Add(element->members, 0)) break;
        definitions.push_back(element->definition);
      }
      if (definitions.size() != elements.size()) continue;
      members = runs.Finish();
      if (members.size() < 2) continue;
      std::ranges::sort(arguments);
    } else {
      if (definitions.size() > 1)
        std::ranges::sort(fields, {}, [](const auto* row) { return row->member.displacement; });
      members = CollectPointeeMembers(fields, 0);
      // A conflicting direct use cannot be dropped to retain only calls.
      if (!fields.empty() && members.empty()) continue;
    }
    std::optional<std::size_t> writer;
    if (store) writer = flow.graph[store->site].Word(store->site) * 4;
    if (writer && (array || !independent) && definitions.size() > 1 && members.size() > 1) {
      for (const auto offset : definitions)
        layout.reloaded_pointees.push_back({offset, layout.reloaded_pointee_layouts.size()});
      layout.reloaded_pointee_layouts.push_back({
          *writer, store->range.begin, std::move(definitions), std::move(members), stride});
      if (array) layout.reloaded_pointee_layouts.back().arguments = std::move(arguments);
    } else if (!arguments.empty()) {
      PlanCallRecord(layout, writer, definitions, arguments, std::move(members));
    }
  }
  std::ranges::sort(layout.reloaded_pointees, {}, &ControlLayout::PointeeSite::offset);
  auto& records = layout.call_pointee_layouts;
  std::ranges::sort(records, {}, [](const auto& record) { return record.definitions.front(); });
  for (std::size_t i = 0; i < records.size(); ++i)
    for (const auto offset : records[i].definitions) layout.call_pointees.push_back({offset, i});
  std::ranges::sort(layout.call_pointees, {}, &ControlLayout::CallView::offset);
}

// Translate fixed callee fields into the caller's element coordinates.
// The index on these runs only bounds the intervals. Actual subscript
// expressions stay attached to their separate physical evaluation sites.
AddressMembers CallElementMembers(
    const ControlLayout& layout, std::span<const std::size_t> arguments,
    const AddressMembers& direct, AddressIndex index) {
  MemberUnion runs(index, arguments.size() + !direct.empty());
  for (auto argument : arguments) {
    const auto& use = layout.local_address_uses[argument];
    const auto* shape = std::get_if<ParameterLayout>(&use.layout);
    if (!use.index_offset || use.index.Stride() != index.Stride() ||
        !shape || shape->index.width || !shape->members ||
        !runs.Add(*shape->members, shape->displacement)) return {};
  }
  if (!direct.empty() && !runs.Add(direct, 0)) return {};
  return runs.Finish();
}

// Preserve the physical use stream. Only the index is grouped, and only
// within one immutable pointer definition. An array element describes
// width and stride, never a shared runtime value of the index register.
void PlanPointees(const Flow& flow, const RegisterFacts& facts, ControlLayout& layout) {
  using artifact::LocalDereference;
  const auto& uses = layout.local_dereferences;
  const auto& calls = layout.local_address_uses;
  const bool indexed_calls = std::ranges::any_of(calls, [](const auto& use) {
    return use.index_offset.has_value();
  });
  if (uses.empty() && !indexed_calls && calls.size() < 2) {
    if (calls.empty()) return;
    const auto* shape = std::get_if<ParameterLayout>(&calls.front().layout);
    if (!shape || shape->index.width) return;
    if (shape->members->size() == 1) return PlanCallField(layout, calls.front(), *shape);
  }
  if (uses.size() == 1 && !uses.front().index.width && !uses.front().member.uses.address &&
      calls.empty()) return;
  auto definition = [&](std::size_t i) { return calls[i].definition; };
  std::vector<std::size_t> by_definition;
  by_definition.reserve(calls.size());
  for (std::size_t i = 0; i < calls.size(); ++i) by_definition.push_back(i);
  std::ranges::sort(by_definition, {}, definition);
  std::vector<const LocalDereference*> order;
  order.reserve(uses.size());
  for (const auto& use : uses) order.push_back(&use);
  auto key = [](const LocalDereference* row) {
    return std::pair{row->definition, row->member.displacement};
  };
  if (!std::ranges::is_sorted(order, {}, key)) std::ranges::sort(order, {}, key);
  auto rows = Dereferences(order);
  auto remaining = std::span<const std::size_t>(by_definition).first(indexed_calls ? calls.size() : 0);
  bool has_cells = false;
  // A partial local layout can still be useful on its own. Remember
  // only exceptions to completeness in ascending definition order.
  std::vector<std::size_t> incomplete;
  while (!rows.empty() || !remaining.empty()) {
    const auto root = std::min(rows.empty() ? SIZE_MAX : rows.front()->definition,
                               remaining.empty() ? SIZE_MAX : definition(remaining.front()));
    std::size_t count = 0, nargs = 0;
    while (count < rows.size() && rows[count]->definition == root) ++count;
    while (nargs < remaining.size() && definition(remaining[nargs]) == root) ++nargs;
    const auto fields = rows.first(count);
    const auto args = remaining.first(nargs);
    rows = rows.subspan(count);
    remaining = remaining.subspan(nargs);
    const auto index = count ? fields.front()->index : calls[args.front()].index;
    const auto stride = index.Stride();
    // One pointer read can establish a typed link to another definition.
    // Keep that link separate from the fields observed through its result.
    if (!stride && count < 2 && (!count || !fields.front()->member.uses.address)) continue;
    auto members = CollectPointeeMembers(fields, stride);
    if (count && members.empty()) continue;
    bool combined = false;
    if (stride && nargs) {
      auto merged = CallElementMembers(layout, args, members, index);
      combined = !merged.empty();
      if (combined) members = std::move(merged);
    }
    artifact::PointeeLayout candidate{root, stride, std::move(members)};
    if (candidate.ScalarCell()) has_cells = true;
    else if (candidate.members.size() < 2 && !candidate.ScalarElementBits()) {
      // A partial view describes just the observed field. Never discard
      // conflicting callees to obtain an apparently consistent interval.
      if (!stride || candidate.members.empty()) continue;
      const bool has_calls = indexed_calls ? nargs != 0
                                           : std::ranges::binary_search(by_definition, root, {}, definition);
      if (has_calls && !combined) continue;
    }
    const auto slot = layout.pointee_layouts.size();
    bool complete = !nargs || combined;
    for (const auto* field : fields) {
      if (field->index_offset) layout.pointee_elements.push_back({*field->index_offset, slot});
      else complete = false;
    }
    if (stride && !complete) incomplete.push_back(root);
    if (combined)
      for (auto arg : args) layout.pointee_elements.push_back({*calls[arg].index_offset, slot});
    layout.pointee_layouts.push_back(std::move(candidate));
  }
  // Keep indexed operands in the grouping so a mixed call-only root
  // cannot manufacture a fixed type by discarding a dynamic observation.
  if (!uses.empty() || !indexed_calls || (facts.frame_sources && facts.frame_sources->reloads.size() > 1) ||
      std::ranges::any_of(calls, [](const auto& use) { return !use.index_offset; }))
    PlanSharedPointees(flow, facts, layout, order, by_definition, incomplete);
  auto& elements = layout.pointee_elements;
  // A shared record owns the declaration for every participating root.
  // Compact before sorting the element sites, while their slots are monotone.
  if (has_cells && (!layout.reloaded_pointees.empty() || !layout.call_pointees.empty())) {
    auto& views = layout.pointee_layouts;
    auto site = elements.begin();
    std::size_t kept = 0;
    for (std::size_t i = 0; i < views.size(); ++i) {
      const auto& view = views[i];
      if (view.ScalarCell() &&
          (std::ranges::binary_search(layout.reloaded_pointees, view.definition, {}, &ControlLayout::PointeeSite::offset) ||
           std::ranges::binary_search(layout.call_pointees, view.definition, {}, &ControlLayout::CallView::offset)))
        continue;
      while (site != elements.end() && site->layout == i) (site++)->layout = kept;
      if (kept != i) views[kept] = std::move(views[i]);
      ++kept;
    }
    views.resize(kept);
  }
  if (elements.size() > 1) {
    std::ranges::sort(elements, {}, &ControlLayout::PointeeSite::offset);
    elements.erase(std::unique(elements.begin(), elements.end()), elements.end());
  }
}

}  // namespace

// Preserve the extension and the original index evaluation point. A
// right shift, a flag-producing operation or a second index cannot be
// represented by one affine subscript.
std::optional<AddressIndex> LocalIndex(const Operation& op, const RegisterRoles& roles) {
  if ((op.op != Op::kAdd && op.op != Op::kSub) || op.immediate || op.bits != 64 ||
      !op.GeneralData() || op.left_stack || op.right_stack || op.LogicalStackWrite() ||
      op.dst == roles.zero || op.flags || op.left_extension.width || op.distance >= 64 ||
      op.right == roles.zero || op.right >= roles.size ||
      op.left == roles.zero || op.left >= roles.size) return {};
  const auto ext = op.right_extension;
  if (ext.width ? (ext.width != 32 && ext.width != 64) : op.shift != Shift::kLeft) return {};
  const auto step = std::uint64_t{1} << op.distance;
  return AddressIndex{static_cast<std::uint8_t>(op.right),
                      static_cast<std::uint8_t>(ext.width ? ext.width : 64),
                      ext.sign, op.op == Op::kSub ? 0 - step : step};
}
std::optional<AddressIndex> PhysicalIndex(const Operation& op, const RegisterRoles& roles) {
  if (!op.memory.Indexed() || op.right == roles.zero) return AddressIndex{};
  if (op.distance >= 64 || (op.right_extension.width != 32 && op.right_extension.width != 64))
    return std::nullopt;
  const auto step = std::uint64_t{1} << op.distance;
  return AddressIndex{static_cast<std::uint8_t>(op.right),
                      static_cast<std::uint8_t>(op.right_extension.width),
                      op.right_extension.sign, op.subtract_offset ? 0 - step : step};
}

// Byte offsets can select overlapping fields. Keep the access width
// independent of the physical stride in reading views.
static unsigned IndexedFieldStride(const Operation& op, const AddressIndex& index) {
  if (op.memory.mode != AddressMode::kRegisterOffset || !op.ReadingFieldAccess() ||
      op.displacement || op.subtract_offset || !index.width) return 0;
  const auto stride = index.Stride();
  return stride == 1 || stride == op.memory.bits / 8u ? static_cast<unsigned>(stride) : 0;
}

static unsigned NaturalElementBytes(const Operation& op, const AddressIndex& index) {
  const auto stride = IndexedFieldStride(op, index);
  return stride == op.memory.bits / 8u ? stride : 0;
}

unsigned ReadingIndexStride(const Operation& op, const RegisterRoles& roles) {
  const auto index = PhysicalIndex(op, roles);
  return index ? IndexedFieldStride(op, *index) : 0;
}

// Associate matching reads and writes with the same address recipe.
// Never coalesce the memory operations themselves. An intervening store
// through another base may still change the value or the pointer slot.
static void PlanLoadedFields(const Flow& flow, const RegisterRoles& roles, ControlLayout& layout) {
  auto& uses = layout.reading_origins->loaded_fields;
  if (uses.empty()) return;
  auto operation = [&](const auto& use) -> const Operation& {
    return *flow.graph[use.site].operation;
  };
  auto displacement = [&](const auto& use) { return use.Offset(operation(use)); };
  std::ranges::sort(uses, [&](const auto& a, const auto& b) {
    // Plan definition-specific fields before filling gaps with frame recipes.
    if (a.current_frame != b.current_frame) return !a.current_frame;
    if (a.definition != b.definition) return a.definition < b.definition;
    return displacement(a) < displacement(b);
  });
  std::size_t kept = 0;
  std::size_t frame_fields = 0;
  for (std::size_t first = 0; first < uses.size();) {
    const auto definition = uses[first].definition;
    if (definition && layout.scalars.bindings[definition - 1].UsesLocalRecord()) {
      // A mutable local shares a layout, never a captured address. Check
      // every interval before publishing any member of this record.
      auto next = first;
      bool conflict = false, distinct = false, read = false, multiple_sites = false;
      while (next < uses.size() && uses[next].definition == definition) {
        const auto& current = operation(uses[next]);
        read |= current.op == Op::kLoad;
        multiple_sites |= uses[next].site != uses[first].site;
        if (next != first) {
          const auto& previous = operation(uses[next - 1]);
          const auto offset = uses[next - 1].Offset(previous);
          const auto begin = uses[next].Offset(current);
          if (begin == offset)
            conflict |= current.memory.bits != previous.memory.bits;
          else {
            distinct = true;
            conflict |= begin < offset + previous.memory.bits / 8;
          }
        }
        ++next;
      }
      const auto& source = layout.scalars.bindings[definition - 1];
      if (!conflict && (multiple_sites || source.call_result_bits) && distinct && read) {
        for (auto i = first; i != next; ++i) {
          layout.scalars.bindings[uses[i].site].loaded_field = true;
          if (i == first || displacement(uses[i]) != displacement(uses[kept - 1]))
            uses[kept++] = uses[i];
          else
            uses[kept - 1].address |= uses[i].address;
        }
      }
      first = next;
      continue;
    }
    const auto& op = operation(uses[first]);
    const auto offset = displacement(uses[first]);
    auto end = offset + op.memory.bits / 8;
    bool conflict = false, read = false, reread = false, write = false, address = false;
    auto first_store = UINT32_MAX;
    std::uint32_t last_load = 0;
    auto next = first;
    while (next < uses.size() && uses[next].definition == uses[first].definition &&
           uses[next].current_frame == uses[first].current_frame) {
      const auto& other = operation(uses[next]);
      const auto begin = displacement(uses[next]);
      if (begin >= end) break;
      conflict |= begin != offset || other.memory.bits != op.memory.bits;
      address |= uses[next].address;
      end = std::max(end, begin + other.memory.bits / 8);
      // Both lanes constrain the layout. Only the first can supply
      // the address expression of the original pair operation.
      if (uses[next].second) {
        ++next;
        continue;
      }
      reread |= read && other.op == Op::kLoad;
      read |= other.op == Op::kLoad;
      write |= other.op == Op::kStore;
      if (other.op == Op::kStore) first_store = std::min(first_store, uses[next].site);
      if (other.op == Op::kLoad) last_load = std::max(last_load, uses[next].site);
      ++next;
    }
    // Site order selects useful names, never a reaching-store proof.
    // A lone save/restore of the same ABI register adds no local role.
    const bool save_pair = !definition && next - first == 2 && op.memory.bits == 64 &&
        (op.dst == roles.link || (op.dst >= roles.first_preserved && op.dst <= roles.last_preserved)) &&
        op.dst == operation(uses[first + 1]).dst;
    const bool shared_slot = uses[first].current_frame
        ? reread || (first_store < last_load && !save_pair)
        : read && write && (definition ||
            (offset >= 0 && (reread || (first_store < last_load && !save_pair))));
    if (!conflict && shared_slot) {
      if (definition) layout.scalars.bindings[definition - 1].repeated_address = true;
      bool assigned = false;
      for (auto i = first; i < next; ++i) {
        if (uses[i].second) continue;
        auto& binding = layout.scalars.bindings[uses[i].site];
        if (uses[first].current_frame && binding.right) {
          if (binding.loaded_field || (binding.response_field &&
              layout.reading_origins->ResponseFields(binding.right - layout.scalars.bindings.size() - 1)))
            continue;
          binding.relative_frame_field = true;
        } else {
          binding.loaded_field = true;
        }
        if (!assigned) uses[kept] = uses[i];
        assigned = true;
      }
      if (assigned) {
        uses[kept].address = address;
        frame_fields += uses[first].current_frame;
        ++kept;
      }
    }
    first = next;
  }
  uses.resize(kept);
  // Restore the definition order required by the emitter's binary searches.
  if (frame_fields) {
    auto end = uses.end() - frame_fields;
    auto first = std::find_if(uses.begin(), end, [](const auto& use) { return use.definition != 0; });
    std::rotate(first, end, uses.end());
  }
}

// A read-only presentation of an address, not evidence of an allocation,
// extent or disjointness. Only reuse a name valid at the actual dereference.
void PlanReadingElements(const Flow& flow, const RegisterRoles& roles, ControlLayout& layout) {
  auto& bindings = layout.scalars.bindings;
  auto& reading = *layout.reading_origins;
  // The mask is only a nomination until every observed interval agrees.
  const auto bases = reading.record_bases;
  std::uint32_t invalid_bases = 0;
  reading.record_bases = 0;
  reading.records.reserve(std::popcount(bases));
  for (auto mask = bases; mask; mask &= mask - 1)
    reading.records.push_back({static_cast<unsigned>(std::countr_zero(mask)), {}});
  std::uint32_t seen = 0, repeated = 0, indices = 0;
  auto observe = [&](unsigned reg) {
    const auto bit = std::uint32_t{1} << reg;
    repeated |= seen & bit;
    seen |= bit;
    return bit;
  };
  // A record here is a set of observations relative to a specific
  // address, not a claim that the address starts an allocation.
  auto append = [&](AddressMembers& members, std::size_t site, std::int64_t delta = 0) {
    const auto& op = *flow.graph[site].operation;
    return VisitReadingMembers(op, bindings[site].FieldAddresses(op.memory.pair),
                               [&](const auto& field) { members.push_back(field); }, delta);
  };
  auto subscript = [&](ScalarBinding& access, const Operation& op) {
    access.reading_subscript = true;
    if (access.entry_subscript) indices |= observe(op.right);
    if (access.entry_store_data) observe(op.dst);
  };
  // A local can change on any incoming edge. Keep its evaluation at
  // the access unless a single loaded value owns the declaration.
  auto indexed_access = [&](ScalarBinding& access, const Operation& op, unsigned stride) {
    if (access.right && access.right <= bindings.size()) {
      auto& source = bindings[access.right - 1];
      if (source.loaded_address && !source.UsesLocalRecord() && !source.reuse_name &&
          source.destination == access.right && !source.inline_next) {
        const auto bytes = op.memory.bits / 8u;
        if (stride == bytes) source.reading_elements |= bytes;
        else source.reading_byte_offsets |= bytes;
        subscript(access, op);
        return;
      }
    }
    access.dynamic_reading_base = true;
    subscript(access, op);
  };
  std::vector<std::uint32_t> reloads;
  for (const auto site : layout.scalars.local_base_sites) {
    auto& access = bindings[site];
    const auto& op = *flow.graph[site].operation;
    if (access.entry_object) {
      const auto bit = std::uint32_t{1} << (access.entry_object - 1);
      if (op.memory.mode == AddressMode::kRegisterOffset) {
        if (const auto stride = ReadingIndexStride(op, roles)) {
          reading.entry_arrays.insert({op.memory.bits / 8u, access.entry_object - 1u,
                                       reading.EntryDelta(site), stride});
          subscript(access, op);
        } else {
          access.entry_object = 0;
        }
        continue;
      }
      if (!(bases & bit)) continue;
      auto& members = reading.records[std::popcount(bases & (bit - 1))].members;
      if (!append(members, site, reading.EntryDelta(site))) {
        invalid_bases |= bit;
        access.entry_object = 0;
      }
      continue;
    }
    if (const auto stride = ReadingIndexStride(op, roles)) {
      if (access.right || layout.scalars.PairOperand(site, op.left))
        indexed_access(access, op, stride);
      continue;
    }
    if (access.right > bindings.size()) {
      // Declaration placement is independent of identity. A loop may
      // refresh one observation, but a joined output has several writers.
      const auto output = access.right - bindings.size() - 1;
      if (output >= layout.scalars.call_outputs.size()) continue;
      const auto& observation = layout.scalars.call_outputs[output];
      if (observation.joined_reply || !observation.repeated_base ||
          observation.definition != access.right || observation.bits != 64 ||
          op.memory.mode != AddressMode::kOffset || !op.ReadingFieldAccess()) continue;
      if (reading.response_fields.empty()) reading.response_fields.resize(layout.scalars.call_outputs.size());
      auto& members = reading.response_fields[output];
      if (members.empty()) members.reserve(2);
      access.response_field = append(members, site);
      continue;
    }
    if (!access.right) continue;
    auto& source = bindings[access.right - 1];
    if (source.reuse_name || source.destination != access.right || source.inline_next) continue;
    const bool fixed = op.memory.mode == AddressMode::kOffset && op.ReadingFieldAccess();
    auto collect = [&] {
      if (!MemoryRange::Project(op.AccessDisplacement(), op.TransferSequence())) return;
      const auto uses = access.FieldAddresses(op.memory.pair);
      reading.loaded_fields.push_back({.definition = access.right, .site = site, .address = uses[0]});
      if (op.memory.pair)
        reading.loaded_fields.push_back({.definition = access.right, .site = site,
                                         .second = true, .address = uses[1]});
    };
    if (source.UsesLocalRecord()) {
      if (fixed) collect();
      continue;
    }
    // A captured frame address has the same immutable SSA lifetime as
    // a loaded pointer. It does not follow subsequent SP adjustments.
    const auto& producer = *flow.graph[access.right - 1].operation;
    const bool frame = producer.DerivesFrameAddress() && !producer.flags &&
                       !producer.StackRegisterOffset() && !producer.AdjustsStack();
    if (fixed && (frame || (source.loaded_address && source.repeated_address))) {
      // An interior pointer can have fields on either side. The signed
      // interval test also rejects partial overlaps that cross zero.
      collect();
      continue;
    }
    if (fixed && source.loaded_address && producer.ScalarOffsetRead() && producer.memory.bits == 64)
      reloads.push_back(site);
  }
  // A prepared register may come from a table whose base has no
  // declaration. Borrow its operands at the load, never at the call.
  for (const auto& input : reading.producers) {
    if (input.joined_input) continue;
    const auto site = input.definition - 1;
    auto& access = bindings[site];
    if (access.reading_subscript || access.entry_object) continue;
    const auto& op = *flow.graph[site].operation;
    if (op.op != Op::kLoad) continue;
    if (const auto stride = ReadingIndexStride(op, roles)) indexed_access(access, op, stride);
  }
  reading.entry_indices = indices & repeated;
  for (auto& members : reading.response_fields) {
    // Repeated reads of one location share its address, never its value.
    // Count uses before coalescing. A solitary access needs no extra name.
    if (members.size() < 2 || !CoalesceDirect(members, MemberAnchor::kInterior) ||
        (members.size() == 1 && !members.front().read)) members.clear();
  }
  PlanLoadedFields(flow, roles, layout);
  // Group only validated, named slots. A stack recipe samples SP at
  // each load. A captured field must have the same immutable SSA base.
  auto load_site = [&](auto site) { return bindings[site].right - 1; };
  std::erase_if(reloads, [&](auto site) {
    const auto load = load_site(site);
    const auto& slot = bindings[load];
    if (slot.response_field && slot.right > bindings.size()) {
      const auto output = slot.right - bindings.size() - 1;
      return !reading.ResponseFields(output) || !layout.scalars.call_outputs[output].inline_observation;
    }
    return !slot.loaded_field || (slot.right && bindings[slot.right - 1].UsesLocalRecord());
  });
  auto key = [&](auto site) {
    const auto load = load_site(site);
    const auto& op = *flow.graph[load].operation;
    // Retain the established declaration order (SP before named bases).
    return std::pair{std::pair{!op.memory.stack, bindings[load].right}, op.AccessDisplacement()};
  };
  std::ranges::sort(reloads, {}, key);
  for (std::size_t i = 0; i < reloads.size();) {
    const auto first = i++;
    while (i < reloads.size() && key(reloads[i]) == key(reloads[first])) ++i;
    if (i - first < 2) continue;
    AddressMembers members;
    bool valid = true;
    for (auto j = first; j < i; ++j) {
      const auto site = reloads[j];
      if (!append(members, site)) {
        valid = false;
        break;
      }
    }
    if (!valid || !CoalesceDirect(members, MemberAnchor::kInterior) || members.size() < 2) continue;
    reading.reload_layouts.push_back({load_site(reloads[first]), std::move(members)});
    for (auto j = first; j < i; ++j) bindings[reloads[j]].reloaded_field = true;
  }
  const auto singles = reading.fixed_accesses.size();
  for (auto& record : reading.records) {
    const auto bit = std::uint32_t{1} << record.reg;
    const auto sites = record.members.size();
    if ((invalid_bases & bit) || !CoalesceDirect(record.members, MemberAnchor::kInterior)) continue;
    if (record.members.size() >= 2) {
      reading.record_bases |= bit;
    } else if (sites >= 2) {
      // Both lanes of a pair are disjoint, so a single surviving interval
      // necessarily came from one field per site. Keep the combined uses.
      reading.fixed_accesses.push_back({record.reg, record.members.front(), sites});
    }
  }
  // The two disjoint sets contain at most one observation per register.
  if (singles && singles != reading.fixed_accesses.size())
    std::ranges::sort(reading.fixed_accesses, {}, &artifact::ReadingAccess::reg);
  if (reading.record_bases != bases)
    std::erase_if(reading.records, [&](const auto& record) {
      return !(reading.record_bases & (std::uint32_t{1} << record.reg));
    });
}

static void ProjectJoinedBases(const Flow& flow, const RegisterRoles& roles, ControlLayout& layout,
                               unsigned result_register) {
  using Access = artifact::JoinedPointee::Access;
  AddressDefinitions definitions{flow, roles, layout, nullptr};
  const auto& bindings = layout.scalars.bindings;
  std::vector<const Access*> order;
  auto materializable = [&](std::size_t site) {
    if (site >= bindings.size() || !definitions.Producer(site + 1, flow.graph[site].operation->dst))
      return false;
    const auto& base = bindings[site];
    return !base.discard_result && !base.member_address && !base.array_view && !base.element_address &&
           !base.reuse_field_address && !base.direct_return && !base.carried_address && !base.element_field_bits;
  };
  for (const auto& group : layout.stateful.joined_bases) {
    artifact::JoinedPointee view;
    for (const auto& [site, selection] : group.uses) {
      const auto& point = flow.graph[site];
      const auto offset = point.Word(site) * 4;
      const auto& op = *point.operation;
      // A physical reload already owns its local layout and fault point.
      if (std::ranges::binary_search(layout.local_dereferences, offset, {},
                                     &artifact::LocalDereference::offset)) continue;
      std::optional<std::size_t> step;
      bool through_copy = false;
      auto index = PhysicalIndex(op, roles);
      if (selection != SIZE_MAX) {
        if (op.memory.Indexed() || !materializable(selection)) continue;
        const auto& address = flow.graph[selection];
        index = LocalIndex(*address.operation, roles);
        step = address.Word(selection) * 4;
        // A copy may outlive the element's lexical scope. Its current
        // address, not the earlier local name, owns the actual access.
        through_copy = bindings[site].right != selection + 1;
      }
      if (!index || (!group.slice_sites.empty() && !index->width)) continue;
      const bool read = op.op == Op::kLoad;
      auto uses = read ? artifact::MemberUses::Read(op.memory.bits, op.bits, op.memory.sign)
                       : artifact::MemberUses{};
      uses.address = read && layout.LoadedAddress(site);
      view.accesses.push_back({offset, {op.AccessDisplacement(), op.memory.bits, read, !read, uses},
                               *index, step, through_copy});
    }
    if (view.accesses.empty()) continue;
    view.slices.reserve(group.slice_sites.size());
    for (auto site : group.slice_sites) {
      const auto& point = flow.graph[site];
      view.slices.push_back({*LocalIndex(*point.operation, roles), point.Word(site) * 4});
    }
    for (auto site : group.calls) {
      const auto& point = flow.graph[site];
      const auto offset = point.Word(site) * 4;
      view.calls.push_back(offset);
      layout.returned_addresses.push_back({offset, point.target, result_register});
    }
    std::ranges::sort(view.calls);
    const auto stride = view.accesses.front().index.Stride();
    if (stride || view.accesses.size() > 1) {
      order.clear();
      for (const auto& access : view.accesses) order.push_back(&access);
      std::ranges::sort(order, {}, [](auto* item) { return item->member.displacement; });
      auto members = CollectPointeeMembers(order, stride);
      // Record fields need an independently materialized element. Direct
      // indexed transfers may only select a single leading field.
      const bool leading = stride && members.size() == 1 && !members.front().displacement;
      const bool record = members.size() > 1 && (!stride || std::ranges::all_of(
          view.accesses, [](const auto& access) { return access.index_offset.has_value(); }));
      if (leading || record) {
        view.stride = stride;
        view.members = std::move(members);
        for (std::size_t level = 0; level < group.slice_sites.size(); ++level) {
          const auto site = group.slice_sites[level];
          if (materializable(site))
            layout.joined_slices.push_back({site + 1, layout.joined_pointees.size(), level});
        }
        for (const auto& access : view.accesses) {
          if (access.index_offset && (layout.joined_elements.empty() ||
              layout.joined_elements.back().offset != *access.index_offset))
            layout.joined_elements.push_back({*access.index_offset, layout.joined_pointees.size()});
          layout.joined_fields.push_back({access.offset, layout.joined_pointees.size(),
                                          access.index_offset, access.through_copy});
        }
      }
    }
    layout.joined_pointees.push_back(std::move(view));
  }
  std::ranges::sort(layout.joined_fields, {}, &ControlLayout::JoinedField::offset);
  std::ranges::sort(layout.joined_elements, {}, &ControlLayout::PointeeSite::offset);
  auto& elements = layout.joined_elements;
  elements.erase(std::ranges::unique(elements).begin(), elements.end());
  // A shared prefix may have incompatible consumers. Keep the original
  // integer definition when another view already owns its local name.
  auto& slices = layout.joined_slices;
  std::ranges::sort(slices, {}, &ControlLayout::JoinedSlice::name);
  std::size_t count = 0;
  for (std::size_t i = 0; i < slices.size();) {
    const auto entry = slices[i++];
    if (i < slices.size() && slices[i].name == entry.name) {
      while (i < slices.size() && slices[i].name == entry.name) ++i;
      continue;
    }
    const auto offset = layout.joined_pointees[entry.layout].slices[entry.level].offset;
    if (!std::ranges::binary_search(elements, offset, {}, &ControlLayout::PointeeSite::offset) &&
        !std::ranges::binary_search(layout.pointee_elements, offset, {}, &ControlLayout::PointeeSite::offset))
      slices[count++] = entry;
  }
  slices.resize(count);
}

void ProjectLocalAddressUses(
    const Flow& flow, const RegisterFacts& facts, const RegisterRoles& roles, ControlLayout& layout,
    std::span<const artifact::AddressArgument> arguments, unsigned result_register) {
  // A load names a new value even when the same frame address was used
  // before. Only follow immutable copies of that value, never a reaching
  // store. Compress shared copy paths, including those ending at a Phi.
  AddressDefinitions definitions{flow, roles, layout, nullptr, result_register};
  auto& bindings = layout.scalars.bindings;
  if (bindings.empty()) return ProjectJoinedBases(flow, roles, layout, result_register);
  auto accept_origin = [&](std::uint32_t name) {
    if (!name) return false;
    const auto& point = flow.graph[name - 1];
    const auto& op = *point.operation;
    if (op.op == Op::kCall) {
      auto& binding = bindings[name - 1];
      if (!binding.returned_address) {
        layout.returned_addresses.push_back({point.Word(name - 1) * 4, point.target, result_register});
        binding.returned_address = true;
      }
      return true;
    }
    if (op.op != Op::kLoad || !op.PlainScalarTransfer() ||
        op.memory.bits != 64 || op.memory.Writeback()) return false;
    bindings[name - 1].loaded_address = true;
    return true;
  };

  auto resolve_address = [&](std::uint32_t& root, AddressIndex& index,
                             std::optional<std::size_t>& index_offset) {
    if (accept_origin(root)) return true;
    if (!root || index.width) return false;
    const auto step = root - 1;
    const auto& address = *flow.graph[step].operation;
    const auto term = LocalIndex(address, roles);
    if (!term) return false;
    root = definitions.Root(bindings[step].left, address.left);
    if (!accept_origin(root)) return false;
    index = *term;
    index_offset = flow.graph[step].Word(step) * 4;
    return true;
  };

  // All three projections are already ordered by physical site. Prefer
  // an established entry origin for the same operand. Do not infer one
  // from an unrelated argument or from a numerically equal displacement.
  auto& result = layout.local_address_uses;
  std::span<const LocalArgument> locals = layout.scalars.call_arguments;
  for (const auto& call : layout.state_calls) {
    if (locals.empty()) break;
    if (!call.observed || (call.parameter_layouts.empty() && call.element_layouts.empty())) continue;
    const auto& point = flow.graph[call.site];
    if (!point.operation || !point.operation->PlainDirectCall()) continue;
    const auto offset = point.Word(call.site) * 4;
    auto slots = call.inputs.Registers();
    if (call.normal.bits) slots &= call.normal.Wide() & ~std::uint32_t{call.normal.references};
    while (!arguments.empty() && arguments.front().offset <= offset) {
      if (arguments.front().offset == offset) slots &= ~(1u << arguments.front().argument);
      arguments = arguments.subspan(1);
    }
    while (!locals.empty() && locals.front().site <= call.site) {
      const auto local = locals.front();
      locals = locals.subspan(1);
      if (local.site != call.site || local.reg >= 32 || !(slots & (1u << local.reg))) continue;
      auto project = [&](const auto& shapes) {
        for (const auto& shape : shapes) {
          if (shape.base != local.reg || !shape.members || shape.members->empty()) continue;
          auto root = definitions.Root(local.definition, local.reg);
          if (!root) return true;
          AddressIndex index{};
          std::optional<std::size_t> index_offset;
          if (!resolve_address(root, index, index_offset)) return true;
          result.push_back({flow.graph[root - 1].Word(root - 1) * 4, offset, point.target,
                            shape, index, index_offset});
          return true;
        }
        return false;
      };
      if (!project(call.parameter_layouts)) project(call.element_layouts);
    }
  }

  // The effect binder captures a right operand only for an unnamed,
  // non-frame base. Recheck the sealed name, not a provisional SSA ID.
  // Compact accepted sites in place for the second (nested pointer) step.
  auto& sites = layout.scalars.local_base_sites;
  auto& uses = layout.local_dereferences;
  for (const auto site : sites) {
    const auto& point = flow.graph[site];
    const auto& op = *point.operation;
    if (!op.PlainFieldTransfer() || op.memory.Writeback() || !bindings[site].right) continue;
    const auto physical = PhysicalIndex(op, roles);
    if (!physical) continue;
    auto index = *physical;
    // A mutable base or Phi may not resolve to one persistent object.
    // Keep the per-use recipe even when origin resolution fails below.
    bindings[site].local_subscript = NaturalElementBytes(op, index) != 0;
    auto root = definitions.Root(bindings[site].right, op.left);
    if (!root) continue;
    std::optional<std::size_t> index_offset;
    if (!resolve_address(root, index, index_offset)) continue;
    const bool read = op.op == Op::kLoad;
    const auto interpretation = read ? artifact::MemberUses::Read(op.memory.bits, op.bits, op.memory.sign)
                                     : artifact::MemberUses{};
    sites[uses.size()] = site;
    uses.push_back({flow.graph[root - 1].Word(root - 1) * 4, point.Word(site) * 4,
                    {op.AccessDisplacement(), op.memory.bits, read, !read, interpretation}, index, index_offset});
  }
  sites.resize(uses.size());
  // A load can itself supply a later base, including across blocks.
  for (std::size_t i = 0; i < uses.size(); ++i)
    uses[i].member.uses.address = layout.LoadedAddress(sites[i]);
  // Calls and direct accesses are visited in separate physical streams.
  std::ranges::sort(layout.returned_addresses, {}, &artifact::ReturnedAddress::definition);
  PlanPointees(flow, facts, layout);
  if (!layout.stateful.joined_bases.empty())
    ProjectJoinedBases(flow, roles, layout, result_register);
}

std::vector<artifact::AddressStep> PlanAddressSteps(
    const Flow& flow, const RegisterFacts& facts, const RegisterRoles& roles, ControlLayout& layout,
    std::span<const artifact::AddressArgument> arguments) {
  // Only after all layout conflicts have been retracted is it safe to
  // expose a path. Every surviving base passed the per-site slot, index
  // and range checks above. Reuse those proofs without copying any suffix.
  std::array<MemberWindow, 8> parents{};
  std::uint32_t accepted = 0;
  for (const auto& shape : layout.parameter_layouts) {
    if (!shape.through_call || shape.base >= parents.size()) continue;
    parents[shape.base] = {shape.displacement, shape.members.get()};
    accepted |= 1u << shape.base;
  }
  std::uint32_t elements = 0;
  for (const auto& shape : layout.element_layouts) {
    if (shape.base >= parents.size()) continue;
    parents[shape.base] = {shape.displacement, shape.members.get()};
    elements |= 1u << shape.base;
  }
  if (!(accepted | elements)) return {};
  std::vector<artifact::AddressStep> steps;
  std::uint32_t proven_words = 0, unknown_range = 0;
  AddressDefinitions definitions{flow, roles, layout, facts.frame_sources.get()};
  auto calls = layout.state_calls;
  std::span<const LocalArgument> locals = layout.scalars.call_arguments;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const auto& argument = arguments[i];
    const auto base = 1u << argument.base;
    if (!((accepted | elements) & base)) continue;
    while (!calls.empty() && flow.graph[calls.front().site].Word(calls.front().site) * 4 < argument.offset)
      calls = calls.subspan(1);
    if (calls.empty()) break;
    const auto& call = calls.front();
    const auto& point = flow.graph[call.site];
    if (point.Word(call.site) * 4 != argument.offset) continue;
    // Element layout evidence can name each real computation, but it
    // never certifies one shared object at a concrete argument path.
    if (accepted & base) steps.push_back({i, point.target});
    const auto projection = parents[argument.base].Project(call, argument, i, point.target,
                                                           layout.argument_layouts);
    const auto* projected = projection == MemberWindow::Projection::kAbsent ? nullptr : &parents[argument.base];
    // Check the selector at its owner. Only a projected callee term or
    // its complete element summary can certify a nonlocal selection.
    if (!argument.index.width && argument.indexed) {
      if (projection == MemberWindow::Projection::kForwardWord) proven_words |= elements & base;
      else unknown_range |= elements & base;
    }
    if (!argument.displacement && !argument.index.width) continue;
    const auto selecting = argument.index.width ? elements & base : 0u;
    if (call.normal.references & (1u << argument.argument)) {
      unknown_range |= selecting;
      continue;
    }
    while (!locals.empty() && (locals.front().site < call.site ||
           (locals.front().site == call.site && locals.front().reg < argument.argument)))
      locals = locals.subspan(1);
    if (!locals.empty() && locals.front().site == call.site && locals.front().reg == argument.argument) {
      if (definitions.Mark(argument, locals.front().definition, projected)) proven_words |= selecting;
      else unknown_range |= selecting;
      continue;
    }
    unknown_range |= selecting;
    if (argument.displacement > 0 && (layout.complete_fields & (1u << argument.base)) &&
        (flow.address_writebacks & (1u << argument.argument))) {
      // A post-index operation loads or stores at the old address and
      // defines the next argument only on its normal edge. Reject an
      // accumulated offset, a second index or a different incoming value.
      const auto update = facts.At(call.site, RegisterFacts::Purpose::kAddressUpdate, argument.argument);
      if (!update || *update >= call.site) continue;
      const auto& op = *flow.graph[*update].operation;
      if (op.displacement != argument.displacement || op.memory.pair || op.memory.Indexed() ||
          op.memory.Authenticated() || op.memory.stack || op.left != argument.argument ||
          op.left == op.dst || !op.GeneralData() || (op.op != Op::kLoad && op.op != Op::kStore))
        continue;
      const auto use = std::ranges::lower_bound(layout.address_uses, *update, {}, &AddressUse::site);
      if (layout.address_uses.empty()) {
        if (argument.index.width || argument.base != op.left || !layout.NamedBase(op, nullptr)) continue;
      } else if (use == layout.address_uses.end() || use->site != *update ||
                 use->input != argument.base || use->displacement || use->index != argument.index ||
                 !layout.NamedBase(op, &*use)) continue;
      layout.address_updates.push_back({static_cast<std::size_t>(*update), call.site, argument.argument});
      // A post-index transfer defines the member on its normal edge.
      // Its named input has just passed the same base and index checks
      // as the field access. Never move the writeback itself.
      if (projected)
        definitions.members.push_back({layout.argument_layouts.size() - 1,
                                       static_cast<std::size_t>(*update), ArgumentDefinition::Origin::kWriteback});
    }
  }
  if (!layout.argument_layouts.empty())
    PlanSubobjects(layout, arguments, definitions.members);
  // A caller can supply the same definition more than once. Conflicting
  // downstream offsets cannot give that definition one scalar view.
  auto& bases = layout.field_bases;
  if (!bases.empty()) {
    if (bases.size() > 1) std::ranges::sort(bases, {}, &FieldBaseUse::definition);
    std::size_t written = 0;
    for (std::size_t i = 0; i < bases.size();) {
      const auto candidate = bases[i++];
      auto& binding = layout.scalars.bindings[candidate.definition - 1];
      bool valid = !binding.array_view && !layout.SubobjectAt(candidate.definition - 1);
      while (i < bases.size() && bases[i].definition == candidate.definition)
        valid &= bases[i++] == candidate;
      if (!valid) binding.element_field_bits = 0;
      else if (candidate.offset || flow.graph[candidate.definition - 1].operation->op == Op::kSub)
        bases[written++] = candidate;
    }
    bases.resize(written);
  }
  // Check every use, including duplicates suppressed by member merging.
  // A forwarding hop has no selecting operand and keeps the callee proof.
  if (const auto proved = proven_words & ~unknown_range)
    for (auto& shape : layout.element_layouts)
      if (proved & (1u << shape.base)) shape.forward_word_indices = true;
  // Definitions cannot cross a call. Several bases used by the same call
  // may be updated in a different order from its argument slots.
  if (layout.address_updates.size() > 1)
    std::ranges::sort(layout.address_updates, {}, &AddressUpdate::definition);
  if (layout.carried_addresses.size() > 1)
    std::ranges::sort(layout.carried_addresses, {}, &CarriedAddress::definition);
  return steps;
}
}  // namespace abcd::native::detail
