// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_ABC_ANNOTATION_INDEX_H_
#define ABCD_ABC_ANNOTATION_INDEX_H_
#include "abcd/abc/metadata_index.h"

namespace abcd::abc {
// Sparse, owner-ordered references for diagnostic exports. Parameter annotation
// tables have a distinct encoding and cannot be interpreted as annotation items.
enum class AnnotationKind { kRuntime, kOrdinary, kRuntimeType, kType };
struct AnnotationRef {
  EntityOffset owner;
  EntityOffset item;
  AnnotationKind kind;
};
using AnnotationIndex = std::vector<AnnotationRef>;
MetadataResult BuildMetadataIndex(const corpus::AbcFile&, const Header&, AnnotationIndex*);
struct AnnotationElement {
  EntityOffset name;
  // Depending on the tag, this word may hold an offset or inline bits.
  std::uint32_t bits;
  std::uint8_t tag;
};
struct AnnotationItem {
  EntityOffset descriptor;
  std::vector<AnnotationElement> elements;
};
std::variant<AnnotationItem, MetadataError> ReadAnnotationItem(
    const corpus::AbcFile&, const Header&, const MetadataIndex&, EntityOffset);
}
#endif
