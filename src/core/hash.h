#pragma once

#include <psa/crypto.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace slidal
{

inline std::optional<std::string> md5_hex(std::string_view bytes)
{
    static const bool ready = psa_crypto_init() == PSA_SUCCESS;
    if (!ready)
        return std::nullopt;

    std::array<std::uint8_t, 16> digest{};
    std::size_t written = 0;
    if (psa_hash_compute(PSA_ALG_MD5,
                         reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size(),
                         digest.data(), digest.size(), &written) != PSA_SUCCESS ||
        written != digest.size())
        return std::nullopt;

    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const std::uint8_t byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    return result;
}

} // namespace slidal
