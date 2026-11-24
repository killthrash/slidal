#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace slidal::tidal
{

struct Session {
    std::string verifier;
    std::string client_unique_key;
    std::string code;
};

struct Tokens {
    std::string access_token;
    std::string refresh_token;
    std::int64_t expires_in{};
};

[[nodiscard]] std::string generate_uuid();
[[nodiscard]] std::string generate_code_verifier();
[[nodiscard]] std::string generate_code_challenge(std::string_view verifier);

[[nodiscard]] std::string build_authorize_url(std::string_view client_id,
                                              std::string_view redirect_uri,
                                              std::string_view scope,
                                              std::string_view client_unique_key,
                                              std::string_view code_challenge);

[[nodiscard]] std::optional<std::string> extract_code(std::string_view redirect_url);

[[nodiscard]] std::optional<Tokens> exchange_code(std::string_view code,
                                                  std::string_view verifier,
                                                  std::string_view client_unique_key,
                                                  std::string_view client_id,
                                                  std::string_view redirect_uri,
                                                  std::string_view scope);

enum class TokenRequestStatus { ok,
                                revoked,
                                transport,
                                failed };

struct TokenRefreshResult {
    std::optional<Tokens> tokens;
    TokenRequestStatus status{TokenRequestStatus::transport};
};

[[nodiscard]] TokenRefreshResult refresh_access_token(std::string_view refresh_token,
                                                      std::string_view client_id);

} // namespace slidal::tidal
