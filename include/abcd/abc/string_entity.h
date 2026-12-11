// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_STRING_ENTITY_H_
#define ABCD_ABC_STRING_ENTITY_H_

#include <string_view>

#include "abcd/memory_limit.h"
#include "abcd/abc/metadata_index.h"

namespace abcd::abc {

struct StringBudget {
  // Additional live string buffers, including temporary MUTF-8 bytes.
  // The caller admits this allowance within the whole-process budget.
  std::size_t bytes = kProcessMemoryBytes;
};

using StringResult = std::variant<std::u16string, MetadataError>;

struct EncodedStringView {
  std::string_view text;
  std::uint32_t utf16_length;
};

// Exact encoded bytes for VM metadata, borrowed until the input file closes.
// The enclosing reader checks file consistency across its metadata operation.
[[nodiscard]] std::variant<EncodedStringView, MetadataError> ReadEncodedStringEntity(
    const corpus::AbcFile& file, const Header& header, EntityOffset offset,
    StringBudget budget = {});

// Reads a direct string entity offset, NOT a regional pool index. Preserves
// every UTF-16 unit, including lone surrogates and encoded NUL. The file
// retains the first successful decode. Each caller receives an owned string.
[[nodiscard]] StringResult ReadStringEntity(const corpus::AbcFile& file,
                                            const Header& header,
                                            EntityOffset offset,
                                            StringBudget budget = {});

}  // namespace abcd::abc

#endif  // ABCD_ABC_STRING_ENTITY_H_
