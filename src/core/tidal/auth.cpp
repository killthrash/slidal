#include "auth.h"
#include "config.h"

#include <windows.h>

#include <bcrypt.h>
#include <rpc.h>

#include <ada.h>
#include <cpr/cpr.h>
#include <simdjson.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <span>

namespace slidal::tidal {

namespace {

constexpr std::string_view k_base64_url = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string base64_url_encode(std::span<const std::uint8_t> bytes)
{
    std::string encoded;
    encoded.reserve((bytes.size() + 2) / 3 * 4);

    std::size_t index = 0;
    for (; index + 3 <= bytes.size(); index += 3) {
        const std::uint32_t block = (std::uint32_t{bytes[index]} << 16) |
                                    (std::uint32_t{bytes[index + 1]} << 8) |
                                    std::uint32_t{bytes[index + 2]};
        encoded.push_back(k_base64_url[(block >> 18) & 0x3F]);
        encoded.push_back(k_base64_url[(block >> 12) & 0x3F]);
        encoded.push_back(k_base64_url[(block >> 6) & 0x3F]);
        encoded.push_back(k_base64_url[block & 0x3F]);
    }

    if (const std::size_t remainder = bytes.size() - index; remainder == 1) {
        const std::uint32_t block = std::uint32_t{bytes[index]} << 16;
        encoded.push_back(k_base64_url[(block >> 18) & 0x3F]);
        encoded.push_back(k_base64_url[(block >> 12) & 0x3F]);
    } else if (remainder == 2) {
        const std::uint32_t block = (std::uint32_t{bytes[index]} << 16) |
                                    (std::uint32_t{bytes[index + 1]} << 8);
        encoded.push_back(k_base64_url[(block >> 18) & 0x3F]);
        encoded.push_back(k_base64_url[(block >> 12) & 0x3F]);
        encoded.push_back(k_base64_url[(block >> 6) & 0x3F]);
    }

    return encoded;
}

std::optional<Tokens> request_tokens(std::string body)
{
    const cpr::Response response =
        cpr::Post(cpr::Url{std::string{config::token_endpoint}},
                  cpr::Header{{"Content-Type", "application/x-www-form-urlencoded; charset=UTF-8"}},
                  cpr::Body{std::move(body)});

    if (response.status_code != 200)
        return std::nullopt;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(response.text).get(root) != simdjson::SUCCESS)
        return std::nullopt;

    std::string_view access;
    if (root["access_token"].get_string().get(access) != simdjson::SUCCESS)
        return std::nullopt;

    Tokens tokens;
    tokens.access_token = access;

    if (std::string_view refresh; root["refresh_token"].get_string().get(refresh) == simdjson::SUCCESS)
        tokens.refresh_token = refresh;

    root["expires_in"].get_int64().get(tokens.expires_in);
    return tokens;
}

} // namespace

std::string generate_uuid()
{
    GUID guid{};
    if (UuidCreate(&guid) != RPC_S_OK)
        return {};

    char buffer[37]{};
    std::snprintf(buffer, sizeof(buffer), "%08lx-%04hx-%04hx-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  guid.Data1, guid.Data2, guid.Data3,
                  static_cast<unsigned>(guid.Data4[0]), static_cast<unsigned>(guid.Data4[1]),
                  static_cast<unsigned>(guid.Data4[2]), static_cast<unsigned>(guid.Data4[3]),
                  static_cast<unsigned>(guid.Data4[4]), static_cast<unsigned>(guid.Data4[5]),
                  static_cast<unsigned>(guid.Data4[6]), static_cast<unsigned>(guid.Data4[7]));

    return buffer;
}

std::string generate_code_verifier()
{
    std::array<std::uint8_t, 32> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        return {};

    return base64_url_encode(bytes);
}

std::string generate_code_challenge(std::string_view verifier)
{
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        return {};

    std::array<std::uint8_t, 32> hash{};
    const NTSTATUS status = BCryptHash(algorithm, nullptr, 0,
                                       reinterpret_cast<PUCHAR>(const_cast<char *>(verifier.data())),
                                       static_cast<ULONG>(verifier.size()),
                                       hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);

    if (status < 0)
        return {};

    return base64_url_encode(hash);
}

std::string build_authorize_url(std::string_view client_id, std::string_view redirect_uri,
                                std::string_view scope, std::string_view client_unique_key,
                                std::string_view code_challenge)
{
    auto url = ada::parse<ada::url_aggregator>(config::authorize_endpoint);
    if (!url)
        return {};

    ada::url_search_params params;
    params.append("appMode", "DESKTOP");
    params.append("consentStatus", "C0002:0,C0004:0");
    params.append("language", "en");
    params.append("client_id", client_id);
    params.append("client_unique_key", client_unique_key);
    params.append("tracking_id", client_unique_key);
    params.append("code_challenge", code_challenge);
    params.append("code_challenge_method", "S256");
    params.append("redirect_uri", redirect_uri);
    params.append("response_type", "code");
    params.append("scope", scope);

    url->set_search(params.to_string());
    return std::string{url->get_href()};
}

std::optional<std::string> extract_code(std::string_view redirect_url)
{
    auto url = ada::parse<ada::url_aggregator>(redirect_url);
    if (!url)
        return std::nullopt;

    ada::url_search_params params{url->get_search()};
    if (auto code = params.get("code"))
        return std::string{*code};

    return std::nullopt;
}

std::optional<Tokens> exchange_code(std::string_view code, std::string_view verifier,
                                    std::string_view client_unique_key, std::string_view client_id,
                                    std::string_view redirect_uri, std::string_view scope)
{
    if (code.empty() || verifier.empty() || client_unique_key.empty())
        return std::nullopt;

    ada::url_search_params params;
    params.append("client_id", client_id);
    params.append("client_unique_key", client_unique_key);
    params.append("code", code);
    params.append("code_verifier", verifier);
    params.append("grant_type", "authorization_code");
    params.append("redirect_uri", redirect_uri);
    params.append("scope", scope);

    return request_tokens(params.to_string());
}

std::optional<Tokens> refresh_access_token(std::string_view refresh_token, std::string_view client_id)
{
    if (refresh_token.empty())
        return std::nullopt;

    ada::url_search_params params;
    params.append("grant_type", "refresh_token");
    params.append("refresh_token", refresh_token);
    params.append("client_id", client_id);

    return request_tokens(params.to_string());
}

} // namespace slidal::tidal
