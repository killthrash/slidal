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
    refresh_token_ = std::move(refresh);
    access_token_.clear();
    expires_at_ = 0;
    return KeychainResult::loaded;
}

void TokenStore::store(const Tokens &tokens)
{
    bool stored = true;
    {
        std::lock_guard lock(mutex_);
        access_token_ = tokens.access_token;
        if (!tokens.refresh_token.empty())
            refresh_token_ = tokens.refresh_token;

        const std::int64_t lifetime = tokens.expires_in > 0 ? tokens.expires_in : k_default_lifetime;
        expires_at_ = now_seconds() + lifetime - k_expiry_slack;

        if (!refresh_token_.empty()) {
            keychain::Error error;
            stored = write_refresh_token(refresh_token_, error);
        }
    }
    if (!stored)
        report_keychain_error("Could not save the sign-in. You may be asked to sign in again.");
}

void TokenStore::clear()
{
    {
        std::lock_guard lock(mutex_);
        access_token_.clear();
        refresh_token_.clear();
        expires_at_ = 0;
    }
    keychain::Error error;
    if (!erase_refresh_token(error))
        report_keychain_error("Could not remove the saved sign-in");
}

bool TokenStore::ensure_fresh()
{
    {
        std::lock_guard lock(mutex_);
        if (!access_token_.empty() && now_seconds() < expires_at_)
            return true;
    }
    return refresh() == RefreshResult::ok;
}

RefreshResult TokenStore::refresh()
{
    std::lock_guard refresh_lock(refresh_mutex_);

    {
        std::lock_guard lock(mutex_);
        if (!access_token_.empty() && now_seconds() < expires_at_)
            return RefreshResult::ok;
    }

    std::string refresh_token;
    {
        std::lock_guard lock(mutex_);
        refresh_token = refresh_token_;
    }
    if (refresh_token.empty())
        return RefreshResult::failed;

    const TokenRefreshResult result = refresh_access_token(refresh_token, config::client_id);
    if (!result.tokens)
    {
        if (result.status == TokenRequestStatus::revoked)
        {
            {
                std::lock_guard lock(mutex_);
                access_token_.clear();
                refresh_token_.clear();
                expires_at_ = 0;
            }
            keychain::Error error;
            if (!erase_refresh_token(error))
                report_keychain_error("Could not remove the saved sign-in");
        }
        return result.status == TokenRequestStatus::revoked ? RefreshResult::revoked
                                                            : RefreshResult::failed;
    }

    store(*result.tokens);
    return RefreshResult::ok;
}

std::string TokenStore::access_token() const
{
    std::lock_guard lock(mutex_);
    return access_token_;
}

} // namespace slidal::tidal
