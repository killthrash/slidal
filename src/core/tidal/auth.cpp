#include "auth.h"
#include "config.h"

#include <ada.h>
#include <cpr/cpr.h>
#include <mbedtls/base64.h>
#include <psa/crypto.h>
#include <simdjson.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>

namespace slidal::tidal
{

namespace
{

bool ensure_psa()
{
    static const bool ready = psa_crypto_init() == PSA_SUCCESS;
    return ready;
}

bool random_bytes(std::span<std::uint8_t> out)
{
    if (!ensure_psa())
        return false;
    return psa_generate_random(out.data(), out.size()) == PSA_SUCCESS;
}

std::string base64_url_encode(std::span<const std::uint8_t> bytes)
{
    std::string standard((bytes.size() + 2) / 3 * 4 + 1, '\0');
    std::size_t written = 0;
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char *>(standard.data()),
                              standard.size(), &written, bytes.data(), bytes.size()) != 0)
        return {};

    standard.resize(written);
    while (!standard.empty() && standard.back() == '=')
        standard.pop_back();
    for (char &c : standard) {
        if (c == '+')
            c = '-';
        else if (c == '/')
            c = '_';
    }
    return standard;
}

std::optional<Tokens> request_tokens(std::string body, TokenRequestStatus *status = nullptr)
{
    const cpr::Response response =
        cpr::Post(cpr::Url{std::string{config::token_endpoint}},
                  cpr::Header{{"Content-Type", "application/x-www-form-urlencoded; charset=UTF-8"}},
                  cpr::Body{std::move(body)},
                  cpr::Timeout{30000},
                  cpr::ConnectTimeout{15000});

    if (status)
        *status = response.status_code == 200 ? TokenRequestStatus::ok
                  : response.status_code == 400 || response.status_code == 401
                      ? TokenRequestStatus::revoked
                  : response.status_code == 0 ? TokenRequestStatus::transport
                                              : TokenRequestStatus::failed;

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
    std::array<std::uint8_t, 16> bytes{};
    if (!random_bytes(bytes))
        return {};

    bytes[6] = (bytes[6] & 0x0F) | 0x40;
    bytes[8] = (bytes[8] & 0x3F) | 0x80;

    char buffer[37]{};
    std::snprintf(buffer, sizeof(buffer),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  bytes[0], bytes[1], bytes[2], bytes[3],
                  bytes[4], bytes[5], bytes[6], bytes[7],
                  bytes[8], bytes[9], bytes[10], bytes[11],
                  bytes[12], bytes[13], bytes[14], bytes[15]);
    return buffer;
}

std::string generate_code_verifier()
{
    std::array<std::uint8_t, 32> bytes{};
    if (!random_bytes(bytes))
        return {};

    return base64_url_encode(bytes);
}

std::string generate_code_challenge(std::string_view verifier)
{
    if (!ensure_psa())
        return {};

    std::array<std::uint8_t, 32> hash{};
    std::size_t written = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256,
                         reinterpret_cast<const std::uint8_t *>(verifier.data()),
                         verifier.size(), hash.data(), hash.size(), &written) != PSA_SUCCESS ||
        written != hash.size())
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

TokenRefreshResult refresh_access_token(std::string_view refresh_token, std::string_view client_id)
{
    if (refresh_token.empty())
        return {};

    ada::url_search_params params;
    params.append("grant_type", "refresh_token");
    params.append("refresh_token", refresh_token);
    params.append("client_id", client_id);

    TokenRefreshResult result;
    result.tokens = request_tokens(params.to_string(), &result.status);
    return result;
}

} // namespace slidal::tidal
