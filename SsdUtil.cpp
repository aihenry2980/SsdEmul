#include "SsdUtil.h"

#include "SsdTypes.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace ssdemul
{
std::string ToLower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

bool StartsWithInsensitive(std::string_view text, std::string_view prefix)
{
    if (text.size() < prefix.size())
    {
        return false;
    }

    for (std::size_t i = 0; i < prefix.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i])))
        {
            return false;
        }
    }

    return true;
}

std::vector<std::string> Tokenize(std::string line)
{
    const std::size_t commentPos = line.find('#');
    if (commentPos != std::string::npos)
    {
        line.resize(commentPos);
    }

    std::istringstream stream(line);
    std::vector<std::string> tokens;
    std::string token;
    while (stream >> token)
    {
        tokens.push_back(token);
    }
    return tokens;
}

std::string FormatBytes(std::uint64_t bytes)
{
    std::ostringstream out;
    out << bytes << " B";

    const auto formatScaled = [&out, bytes](double divisor, std::string_view suffix) {
        out << " (" << std::fixed << std::setprecision(2) << (static_cast<double>(bytes) / divisor) << ' ' << suffix
            << ")";
    };

    if (bytes >= GiB)
    {
        formatScaled(static_cast<double>(GiB), "GiB");
    }
    else if (bytes >= MiB)
    {
        formatScaled(static_cast<double>(MiB), "MiB");
    }
    else if (bytes >= KiB)
    {
        formatScaled(static_cast<double>(KiB), "KiB");
    }

    return out.str();
}

std::string HexPreview(const std::vector<std::uint8_t>& data, std::size_t limit)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    const std::size_t previewBytes = std::min(limit, data.size());
    for (std::size_t i = 0; i < previewBytes; ++i)
    {
        if (i != 0)
        {
            out << ' ';
        }
        out << std::setw(2) << static_cast<unsigned>(data[i]);
    }
    if (data.size() > previewBytes)
    {
        out << " ...";
    }
    return out.str();
}

std::uint64_t Fnv1a64(const std::vector<std::uint8_t>& data)
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (const auto value : data)
    {
        hash ^= value;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::uint64_t ParseUnsigned(std::string_view text, const char* fieldName)
{
    std::size_t consumed = 0;
    const std::string token(text);
    std::uint64_t value = 0;
    try
    {
        value = std::stoull(token, &consumed, 0);
    }
    catch (const std::exception&)
    {
        throw std::runtime_error(std::string("invalid numeric value for ") + fieldName + ": " + token);
    }

    if (consumed != token.size())
    {
        throw std::runtime_error(std::string("invalid numeric value for ") + fieldName + ": " + token);
    }

    return value;
}

std::vector<std::uint8_t> BuildPatternPayload(std::size_t bytes, const std::string& patternToken)
{
    std::vector<std::uint8_t> payload(bytes, 0);
    if (bytes == 0 || patternToken.empty())
    {
        return payload;
    }

    if (StartsWithInsensitive(patternToken, "0x"))
    {
        const auto value = ParseUnsigned(patternToken, "pattern");
        if (value > 0xFF)
        {
            throw std::runtime_error("hex fill pattern must be a single byte, for example 0xAA");
        }

        std::fill(payload.begin(), payload.end(), static_cast<std::uint8_t>(value));
        return payload;
    }

    for (std::size_t i = 0; i < bytes; ++i)
    {
        payload[i] = static_cast<std::uint8_t>(patternToken[i % patternToken.size()]);
    }
    return payload;
}
} // namespace ssdemul
