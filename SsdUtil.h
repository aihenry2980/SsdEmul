#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ssdemul
{
[[nodiscard]] std::string ToLower(std::string text);
[[nodiscard]] bool StartsWithInsensitive(std::string_view text, std::string_view prefix);
[[nodiscard]] std::vector<std::string> Tokenize(std::string line);
[[nodiscard]] std::string FormatBytes(std::uint64_t bytes);
[[nodiscard]] std::string HexPreview(const std::vector<std::uint8_t>& data, std::size_t limit);
[[nodiscard]] std::uint64_t Fnv1a64(const std::vector<std::uint8_t>& data);
[[nodiscard]] std::uint64_t ParseUnsigned(std::string_view text, const char* fieldName);
[[nodiscard]] std::vector<std::uint8_t> BuildPatternPayload(std::size_t bytes, const std::string& patternToken);
} // namespace ssdemul
