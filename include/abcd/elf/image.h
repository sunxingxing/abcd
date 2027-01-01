// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <optional>
#include "abcd/artifact/image.h"
namespace abcd::elf {
enum class Kind : std::uint16_t { kObject = 1, kExecutable = 2, kShared = 3 };
struct Object {
  Kind kind;
  std::uint64_t entry;
  artifact::Image image;
  std::vector<artifact::CodeWindow> code_windows{};
  // A symbol or loader hook supplies an entry. The declaration has no
  // code until the selected decoder proves a closed body in this window.
  struct SymbolWindow {
    artifact::Function declaration;
    artifact::CodeWindow window;
  };
  std::vector<SymbolWindow> symbol_windows{};
  // Physical destinations of direct calls, without entry or ABI evidence.
  std::vector<artifact::CodeWindow> executable_sections{};
  // Unclaimed instruction windows in the linked image. These carry no
  // entry evidence and exclude all symbol, mapping and fixup conflicts.
  std::vector<artifact::CodeWindow> call_windows{};
  std::optional<artifact::ModuleInfo> module{};
  std::vector<artifact::ProcedureDefinition> procedure_definitions{};
  std::vector<artifact::ProcedureResolver> resolver_slots{};
  bool HasProcedureSlots() const {
    return (module && !module->procedure_slots.empty()) || !procedure_definitions.empty() ||
           !resolver_slots.empty();
  }
  void ClearProcedureSlots() {
    if (module) {
      module->procedure_slots.clear();
      module->pointer_definitions.clear();
      module->object_slots.clear();
    }
    procedure_definitions.clear();
    resolver_slots.clear();
  }
  std::vector<artifact::CodeWindow> linkage_code{};
  std::vector<artifact::DataWindow> read_only_data{};
  artifact::Bytes ReadOnlyData(artifact::VirtualAddress address) const;
  // Borrow the validated ordinary RELR stream. Checkpoints point to
  // encoded words, not to individual expanded writes.
  struct Checkpoint {
    std::uint64_t base, position;
  };
  artifact::Bytes relative_words{};
  std::vector<Checkpoint> checkpoints{};
  std::vector<artifact::DataWindow> relative_data{};
  // Executable addends of unique ordinary relative writes, in slot order.
  struct RelativeWrite {
    std::uint64_t address;
    artifact::VirtualAddress target;
  };
  std::vector<RelativeWrite> relative_writes{};
  // Keep non-code addends out of sparse code table walks. Compressed
  // writes use the same restart points and file windows as code pointers.
  std::vector<RelativeWrite> data_writes{};
  struct DataExtent {
    std::uint64_t address, size;
  };
  std::vector<DataExtent> data_extents{};
  std::optional<artifact::VirtualAddress> InitialDataPointer(artifact::VirtualAddress slot) const;
  std::vector<artifact::RelativeCodeSlot> InitialCodeSlots(
      artifact::VirtualAddress base, unsigned stride, std::uint64_t upper) const;
  // Linked-image declarations, independent of the host and loader.
  bool bti_compatible = false;
  bool bti_plt = false;  // Linker declaration, scoped to procedure stubs.
  // Indexed like image.functions. Populated only when every loader write
  // was bounded outside code but procedure linkage metadata was inconsistent.
  std::vector<artifact::Function> unbound_functions{};
  bool return_address_signing = false;
  artifact::Bytes CodeAt(std::uint64_t address) const;
  const artifact::ImportWrite* ProcedureSlot(std::uint64_t address) const;
};
struct Error {
  std::string_view reason;
};
bool Matches(artifact::Bytes bytes);
std::variant<Object, Error> Parse(artifact::Bytes bytes);
}  // namespace abcd::elf
