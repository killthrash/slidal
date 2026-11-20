#include "token_store.h"

#include "config.h"

#include <keychain/keychain.h>

#include <chrono>

namespace slidal::tidal {

namespace {

constexpr std::string_view k_package = "slidal";
constexpr std::string_view k_service = "slidal";
constexpr std::string_view k_key     = "refresh_token";

constexpr std::int64_t k_default_lifetime = 14400;
constexpr std::int64_t k_expiry_slack     = 300;

std::int64_t now_seconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string read_refresh_token(keychain::Error &error)
{
    return keychain::getPassword(std::string{k_package}, std::string{k_service},
                                 std::string{k_key}, error);
}

bool write_refresh_token(std::string_view token, keychain::Error &error)
{
    keychain::setPassword(std::string{k_package}, std::string{k_service}, std::string{k_key},
                          std::string{token}, error);
    return !error;
}

bool erase_refresh_token(keychain::Error &error)
{
    keychain::deletePassword(std::string{k_package}, std::string{k_service}, std::string{k_key},
                             error);
    return !error || error.type == keychain::ErrorType::NotFound;
}

} // namespace

void TokenStore::set_on_keychain_error(std::function<void(std::string)> on_error)
{
    std::lock_guard lock(mutex_);
    on_keychain_error_ = std::move(on_error);
}

void TokenStore::report_keychain_error(std::string message)
{
    std::function<void(std::string)> on_error;
    {
        std::lock_guard lock(mutex_);
        on_error = on_keychain_error_;
    }
    if (on_error)
        on_error(std::move(message));
}

KeychainResult TokenStore::load()
{
    keychain::Error error;
    std::string refresh = read_refresh_token(error);
    if (error) {
        report_keychain_error("Could not read the saved sign-in");
        return KeychainResult::error;
    }
    if (refresh.empty())
        return KeychainResult::empty;

    std::lock_guard lock(mutex_);
    ++session_;
    refresh_token_ = std::move(refresh);
    access_token_.clear();
    expires_at_ = 0;
    return KeychainResult::loaded;
}

void TokenStore::store(const Tokens &tokens)
{
    bool stored;
    {
        std::lock_guard lock(mutex_);
        ++session_;
        refresh_token_.clear();
        stored = store_locked(tokens);
    }
    if (!stored)
        report_keychain_error("Could not save the sign-in. You may be asked to sign in again.");
}

bool TokenStore::store_locked(const Tokens &tokens)
{
    access_token_ = tokens.access_token;
    if (!tokens.refresh_token.empty())
        refresh_token_ = tokens.refresh_token;

    const std::int64_t lifetime = tokens.expires_in > 0 ? tokens.expires_in : k_default_lifetime;
    expires_at_ = now_seconds() + lifetime - k_expiry_slack;

    keychain::Error error;
    return refresh_token_.empty() ? erase_refresh_token(error)
                                  : write_refresh_token(refresh_token_, error);
}

void TokenStore::clear()
{
    bool erased;
    {
        std::lock_guard lock(mutex_);
        ++session_;
        access_token_.clear();
        refresh_token_.clear();
        expires_at_ = 0;
        keychain::Error error;
        erased = erase_refresh_token(error);
    }
    if (!erased)
        report_keychain_error("Could not remove the saved sign-in");
}

RefreshResult TokenStore::refresh(std::uint64_t session)
{
    std::lock_guard refresh_lock(refresh_mutex_);

    std::string refresh_token;
    {
        std::lock_guard lock(mutex_);
        if (session != session_)
            return RefreshResult::failed;
        if (!access_token_.empty() && now_seconds() < expires_at_)
            return RefreshResult::ok;
        refresh_token = refresh_token_;
    }
    if (refresh_token.empty())
        return RefreshResult::failed;

    const TokenRefreshResult result = refresh_access_token(refresh_token, config::client_id);
    if (!result.tokens && result.status != TokenRequestStatus::revoked)
        return RefreshResult::failed;

    bool persisted;
    {
        std::lock_guard lock(mutex_);
        if (session != session_)
            return RefreshResult::failed;
        if (result.tokens) {
            persisted = store_locked(*result.tokens);
        } else {
            access_token_.clear();
            refresh_token_.clear();
            expires_at_ = 0;
            keychain::Error error;
            persisted = erase_refresh_token(error);
        }
    }
    if (!persisted)
        report_keychain_error(result.tokens ? "Could not save the sign-in. You may be asked to sign in again."
                                            : "Could not remove the saved sign-in");
    return result.tokens ? RefreshResult::ok : RefreshResult::revoked;
}

std::uint64_t TokenStore::session() const
{
    std::lock_guard lock(mutex_);
    return session_;
}

std::string TokenStore::access_token(std::uint64_t session) const
{
    std::lock_guard lock(mutex_);
    return session == session_ ? access_token_ : std::string{};
}

} // namespace slidal::tidal
