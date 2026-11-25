#pragma once

#include "auth.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace slidal::tidal
{

enum class KeychainResult { ok,
                            empty,
                            loaded,
                            error };
enum class KeychainError { read_failed, write_failed, remove_failed };

enum class RefreshResult { ok,
                           revoked,
                           failed };

class TokenStore
{
  public:
    [[nodiscard]] KeychainResult load();
    void store(const Tokens &tokens);
    void clear();

    [[nodiscard]] RefreshResult refresh(std::uint64_t session);

    [[nodiscard]] std::uint64_t session() const;
    [[nodiscard]] std::string access_token(std::uint64_t session) const;

    void set_on_keychain_error(std::function<void(KeychainError)> on_error);

  private:
    bool store_locked(const Tokens &tokens);
    void report_keychain_error(KeychainError error);

    mutable std::mutex mutex_;
    std::mutex refresh_mutex_;
    std::string access_token_;
    std::string refresh_token_;
    std::uint64_t session_{0};
    std::int64_t expires_at_{0};
    std::function<void(KeychainError)> on_keychain_error_;
};

} // namespace slidal::tidal
