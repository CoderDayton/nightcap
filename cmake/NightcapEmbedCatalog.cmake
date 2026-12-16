# Writes INPUT into OUTPUT as the bytes of kNightcapBuiltinCatalog, the catalog
# the built-in HostAbi profiles are parsed from. Run with cmake -P.

file(READ "${INPUT}" hex HEX)
string(LENGTH "${hex}" hex_length)
math(EXPR size "${hex_length} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
# Wrap the initializer so the generated file stays readable in a diff.
string(REGEX REPLACE "((0x[0-9a-f][0-9a-f],){16})" "\\1\n" bytes "${bytes}")

set(source "// Generated from ${INPUT}. Do not edit.
#include <cstddef>

namespace mocktail::compat {

extern const unsigned char kNightcapBuiltinCatalog[];
extern const std::size_t kNightcapBuiltinCatalogSize;

const unsigned char kNightcapBuiltinCatalog[] = {
${bytes}0};
const std::size_t kNightcapBuiltinCatalogSize = ${size};

}  // namespace mocktail::compat
")
file(WRITE "${OUTPUT}" "${source}")
