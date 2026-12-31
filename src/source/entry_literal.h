// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ENTRY_LITERAL_H_
#define ABCD_SOURCE_ENTRY_LITERAL_H_

#include <optional>
#include <string>

namespace abcd::abc {
struct Header;
struct MetadataIndex;
class MethodLookup;
}  // namespace abcd::abc
namespace abcd::corpus {
class AbcFile;
}

namespace abcd::source {
class ClassCreator;
class FunctionContext;

// The unique string used to initialize slot zero in each ordinary module
// frame captured at this class site. Includes an independent check for
// writes by other members and their closures.
[[nodiscard]] std::optional<std::u16string> ReadEntryLiteral(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, ClassCreator, const FunctionContext&);
}  // namespace abcd::source
#endif
