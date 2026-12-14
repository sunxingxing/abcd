// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/structure/record_writer.h"

#include "abcd/abc/call_type.h"
#include "abcd/abc/method_proto.h"
#include "abcd/corpus/abc_file.h"
#include "record_text.h"
#include "abcd/structure/source_details.h"

namespace abcd::structure {
std::u16string RecordText::Read(abc::EntityOffset offset) const {
  auto value =
      abc::ReadStringEntity(file, header, offset);
  if (const auto* error = std::get_if<abc::MetadataError>(&value))
    throw StructureFailure{offset, *error};
  return std::get<std::u16string>(std::move(value));
}
void RecordText::String(std::ostream& out, std::u16string_view value) const {
  const auto result =
      source::WriteStringLiteral(value, out);
  if (const auto* error = std::get_if<source::EmitError>(&result))
    throw StructureFailure{{}, *error};
}
void RecordText::String(std::ostream& out, abc::EntityOffset offset) const {
  String(out, Read(offset));
}
namespace {
const char* Kind(abc::FunctionKind kind) {
  switch (kind) {
    case abc::FunctionKind::kNone:
      return "none";
    case abc::FunctionKind::kBaseConstructor:
      return "base_constructor";
    case abc::FunctionKind::kArrow:
      return "arrow";
    case abc::FunctionKind::kGenerator:
      return "generator";
    case abc::FunctionKind::kAsync:
      return "async";
    case abc::FunctionKind::kAsyncGenerator:
      return "async_generator";
    case abc::FunctionKind::kAsyncArrow:
      return "async_arrow";
    case abc::FunctionKind::kConcurrent:
      return "concurrent";
  }
  std::terminate();
}
void OptionalOffset(std::ostream& out,
                    std::optional<abc::EntityOffset> offset) {
  if (offset)
    out << offset->value;
  else
    out << "null";
}
void Flag(std::ostream& out, std::optional<bool> value) {
  if (value)
    out << (*value ? "true" : "false");
  else
    out << "null";
}
void WriteProto(const RecordText& text, const abc::MetadataIndex& index,
                abc::EntityOffset offset, std::ostream& out) {
  const auto decoded = abc::ReadMethodProto(text.file, text.header, index, offset);
  if (const auto* error = std::get_if<abc::MetadataError>(&decoded)) {
    if (*error == abc::MetadataError::kFileChanged || *error == abc::MetadataError::kRead ||
        *error == abc::MetadataError::kResourceLimit) throw StructureFailure{offset, *error};
    out << ",\"proto_error\":" << static_cast<unsigned>(*error);
    return;
  }
  const auto& proto = std::get<abc::MethodProto>(decoded);
  const auto write = [&](const abc::ProtoType& type) {
    constexpr std::string_view labels[]{"", "void", "u1", "i8", "u8", "i16", "u16", "i32",
        "u32", "f32", "f64", "i64", "u64", "reference", "tagged"};
    static_assert(std::size(labels) == static_cast<unsigned>(abc::ProtoKind::kTagged) + 1);
    out << "{\"kind\":\"" << labels[static_cast<unsigned>(type.kind)] << '"';
    if (type.descriptor) {
      try {
        const auto name = text.Read(*type.descriptor);
        out << ",\"descriptor\":";
        text.String(out, name);
      } catch (const StructureFailure& failure) {
        const auto* error = std::get_if<abc::MetadataError>(&failure.error);
        if (!error || *error == abc::MetadataError::kFileChanged || *error == abc::MetadataError::kRead ||
            *error == abc::MetadataError::kResourceLimit) throw;
        out << ",\"descriptor_error\":" << static_cast<unsigned>(*error);
      }
    }
    out << '}';
  };
  out << ",\"vm_signature\":{\"return_type\":";
  write(proto.result);
  out << ",\"arguments\":[";
  bool comma = false;
  for (const auto& argument : proto.arguments) {
    if (comma) out << ',';
    comma = true;
    write(argument);
  }
  out << "]}";
}
void WriteMethod(const RecordText& text, const abc::MetadataIndex& index,
                 const abc::MethodLookup& lookup, const abc::MethodInfo& method,
                 std::ostream& out, std::ostream& declaration) {
  const auto parsed =
      abc::DecodeMethodAttributes(method.access_flags, text.header.profile);
  if (const auto* error = std::get_if<abc::MethodAttributeError>(&parsed))
    throw StructureFailure{method.offset, *error};
  const auto attributes = std::get<abc::MethodAttributes>(parsed);
  const auto name = text.Read(method.name_offset);
  out << "{\"entity\":" << method.offset.value << ",\"encoded_name\":";
  text.String(out, name);
  WriteAnnotations(text, index, method.offset, out);
  out << ",\"runtime_name\":";
  bool ascii = true;
  for (const auto ch : name) ascii &= ch != 0 && ch < 0x80;
  if (ascii && !name.empty()) {
    std::u16string_view runtime = name;
    if (runtime.front() == u'#') {
      runtime.remove_prefix(runtime.find_last_of(u'#') + 1);
      const auto suffix = runtime.find_last_of(u'^');
      if (suffix != std::u16string_view::npos)
        runtime = runtime.substr(0, suffix);
    }
    text.String(out, runtime);
  } else
    out << "null";
  out << ",\"initial_kind\":\"" << Kind(attributes.kind)
      << "\",\"sendable\":" << (attributes.sendable ? "true" : "false")
      << ",\"debug_info\":";
  OptionalOffset(out, method.debug_info);
  out << ",\"proto\":";
  OptionalOffset(out, method.proto_offset);
  if (method.proto_offset) WriteProto(text, index, *method.proto_offset, out);
  out << ",\"abi\":";
  declaration << "// method " << method.offset.value << " ";
  text.String(declaration, name);
  declaration << " kind=" << Kind(attributes.kind);
  std::optional<abc::FrameLayout> method_frame;
  if (method.code) {
    const auto call =
        abc::ReadCallType(text.file, text.header, index, method.annotations);
    if (const auto* error = std::get_if<abc::MetadataError>(&call))
      throw StructureFailure{method.offset, *error};
    const auto frame = abc::BuildFrameLayout(
        method.code->registers, method.code->arguments,
        abc::DecodeCallFlags(std::get<abc::CallType>(call).value));
    if (const auto* error = std::get_if<abc::FrameError>(&frame))
      throw StructureFailure{method.offset, *error};
    const auto& layout = std::get<abc::FrameLayout>(frame);
    method_frame = layout;
    out << "{\"local_slots\":" << layout.locals
        << ",\"parameter_slots\":" << layout.parameters
        << ",\"first_parameter\":" << layout.first_parameter.value
        << ",\"parameter_names\":null,\"parameter_types\":null,\"return_type\":"
           "null}";
    declaration << " parameter_slots=" << layout.parameters;
  } else
    out << "null";
  out << ",\"debug\":";
  WriteDebugStructure(text, method, out, method_frame ? &*method_frame : nullptr);
  WriteClassSites(text, index, lookup, method, out,
                  method_frame ? &*method_frame : nullptr);
  out << '}';
  declaration << " (scope and source signature unresolved)\n";
}
}  // namespace

std::variant<RecordCounts, StructureFailure> WriteRecordStructure(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::RecordInfo& record, abc::FilePackaging packaging,
    std::ostream& metadata, std::ostream& declarations,
    const RecordModuleStructure* resolved_module, SourceDetails* details) {
  std::ostream out(metadata.rdbuf()), declaration(declarations.rdbuf());
  const RecordText text(file, header, details);
  try {
    if (record.first_method > index.methods.size() ||
        record.method_count > index.methods.size() - record.first_method ||
        record.first_field > index.fields.size() ||
        record.field_count > index.fields.size() - record.first_field)
      return StructureFailure{record.offset, StructureFault::kMemberRange};
    RecordCounts counts{record.method_count, record.field_count};
    out << "{\"schema\":1,\"view\":\"structure_only\",\"entity\":"
        << record.offset.value << ",\"descriptor\":";
    text.String(out, record.offset);
    out << ",\"source_file\":";
    if (record.source_file)
      text.String(out, *record.source_file);
    else
      out << "null";
    WriteAnnotations(text, index, record.offset, out);
    WriteSourceIdentity(text, index, record, out);
    declaration << "// ABC structural declaration view. No function bodies "
                   "recovered.\n// record ";
    text.String(declaration, record.offset);
    declaration
        << "\n// Method inventory below does not imply module/class scope.\n";
    out << ",\"module\":";
    const auto write_module = [&](const abc::RecordAttributes& attributes, const abc::ModuleInfo* module) {
      if (module) {
        if (details) details->requests.emplace(*module);
        counts.requests = module->requests.size();
        counts.imports = module->imports.size() + module->namespace_imports.size();
        counts.exports = module->local_exports.size() + module->indirect_exports.size() + module->star_exports.size();
        WriteModuleStructure(text, *module, out, declaration);
      } else {
        out << "null";
      }
      out << ",\"common_js\":";
      Flag(out, attributes.common_js);
      out << ",\"top_level_await\":";
      Flag(out, attributes.top_level_await);
    };
    if (resolved_module) {
      write_module(resolved_module->attributes, resolved_module->module);
    } else if (packaging == abc::FilePackaging::kMerged) {
      const auto parsed = abc::ReadMergedRecordAttributes(
          file, header, index, record);
      if (const auto* error = std::get_if<abc::AttributeFailure>(&parsed))
        throw StructureFailure{record.offset, *error};
      const auto& attributes = std::get<abc::RecordAttributes>(parsed);
      if (attributes.module) {
        const auto decoded = abc::ReadModuleInfo(
            file, header, *attributes.module, attributes.request_phases);
        if (const auto* error = std::get_if<abc::ModuleFailure>(&decoded))
          throw StructureFailure{record.offset, *error};
        write_module(attributes, &std::get<abc::ModuleInfo>(decoded));
      } else {
        write_module(attributes, nullptr);
      }
    } else {
      out << "null,\"module_status\":\"bundle_ownership_unresolved\"";
    }
    out << ",\"record_fields\":[";
    bool comma = false;
    for (const auto& field :
         std::span(index.fields)
             .subspan(record.first_field, record.field_count)) {
      if (field.owner_offset != record.offset)
        throw StructureFailure{field.offset, StructureFault::kOwner};
      if (comma) out << ',';
      comma = true;
      out << "{\"entity\":" << field.offset.value << ",\"name\":";
      text.String(out, field.name_offset);
      out << ",\"type_index\":" << field.type_index.value
          << ",\"access_flags\":" << field.access_flags << ",\"value\":";
      if (field.value)
        out << "{\"encoding\":" << static_cast<unsigned>(field.value->encoding)
            << ",\"bits\":" << field.value->bits << '}';
      else
        out << "null";
      out << '}';
    }
    out << "],\"methods\":[";
    comma = false;
    for (const auto& method :
         std::span(index.methods)
             .subspan(record.first_method, record.method_count)) {
      if (method.owner_offset != record.offset)
        throw StructureFailure{method.offset, StructureFault::kOwner};
      if (comma) out << ',';
      comma = true;
      if (details && method.name == abc::kDefaultEntryMethod) details->entry = method.offset;
      WriteMethod(text, index, lookup, method, out, declaration);
    }
    out << "],\"pending\":[\"class_layout\",\"globals\",\"local_scopes\","
           "\"source_signatures\",\"bodies\"]}\n";
    declaration << "export {};\n";
    if (!out || !declaration)
      return StructureFailure{record.offset, StructureFault::kWrite};
    if (file.CheckUnchanged())
      return StructureFailure{record.offset, abc::MetadataError::kFileChanged};
    return counts;
  } catch (const StructureFailure& failure) {
    if (!out || !declaration)
      return StructureFailure{record.offset, StructureFault::kWrite};
    return failure;
  } catch (const std::bad_alloc&) {
    if (!out || !declaration)
      return StructureFailure{record.offset, StructureFault::kWrite};
    return StructureFailure{record.offset, StructureFault::kResourceLimit};
  } catch (const std::ios_base::failure&) {
    return StructureFailure{record.offset, StructureFault::kWrite};
  }
}
}  // namespace abcd::structure
