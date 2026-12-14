// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_ABC_METHOD_PROTO_H_
#define ABCD_ABC_METHOD_PROTO_H_
#include "abcd/abc/metadata_index.h"
namespace abcd::abc {
// Pinned libpandafile/types.yaml. These are VM types, not TypeScript types.
enum class ProtoKind : std::uint8_t {
  kVoid = 1, kU1, kI8, kU8, kI16, kU16, kI32, kU32, kF32, kF64,
  kI64, kU64, kReference, kTagged
};
struct ProtoType {
  ProtoKind kind;
  std::optional<EntityOffset> descriptor;
};
struct MethodProto {
  ProtoType result;
  std::vector<ProtoType> arguments;
};
std::variant<MethodProto, MetadataError> ReadMethodProto(
    const corpus::AbcFile&, const Header&, const MetadataIndex&, EntityOffset);
}
#endif
