#include "request.h"
#include "config.h"

#include <cpr/cpr.h>
#include <psa/crypto.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

namespace slidal::last_fm
{

namespace
{

std::string sign(const Parameters &params)
{
    std::string signature_input;
    for (const auto &[name, value] : params)
        signature_input += name + value;
    signature_input += config::api_secret;

    std::array<std::uint8_t, PSA_HASH_LENGTH(PSA_ALG_MD5)> hash{};
    std::size_t written = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_MD5,
                         reinterpret_cast<const std::uint8_t *>(signature_input.data()),
                         signature_input.size(), hash.data(), hash.size(), &written) != PSA_SUCCESS ||
        written != hash.size())
        return {};

    constexpr std::string_view hex = "0123456789abcdef";
    std::string signature;
    signature.reserve(hash.size() * 2);
    for (auto byte : hash) {
        signature += hex[byte >> 4];
        signature += hex[byte & 0x0f];
    }
    return signature;
}

}

bool request(simdjson::dom::parser &parser, simdjson::dom::element &root,
             Parameters params, bool post, long &status)
{
    params.emplace("api_key", config::api_key);
    auto signature = sign(params);
    if (signature.empty())
        return false;
    params.emplace("api_sig", std::move(signature));
    params.emplace("format", "json");

    const cpr::Url url{config::api_endpoint};
    const cpr::ConnectTimeout connect_timeout{config::connect_timeout};
    const cpr::Timeout timeout{config::request_timeout};
    const cpr::Redirect redirect{false};
    cpr::Response response;
    if (post) {
        cpr::Payload body{};
        for (const auto &[name, value] : params)
            body.Add(cpr::Pair{name, value});
        response = cpr::Post(url, std::move(body), connect_timeout, timeout, redirect);
    } else {
        cpr::Parameters query;
        for (const auto &[name, value] : params)
            query.Add(cpr::Parameter{name, value});
        response = cpr::Get(url, std::move(query), connect_timeout, timeout, redirect);
    }
    status = response.status_code;
    return parser.parse(response.text).get(root) == simdjson::SUCCESS;
}

}
