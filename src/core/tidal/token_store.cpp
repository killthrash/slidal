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

std::string read_refresh_token()
{
    keychain::Error error;
    return keychain::getPassword(std::string{k_package}, std::string{k_service}, std::string{k_key},
                                 error);
}

void write_refresh_token(std::string_view token)
{
    keychain::Error error;
    keychain::setPassword(std::string{k_package}, std::string{k_service}, std::string{k_key},
                          std::string{token}, error);
}

void erase_refresh_token()
{
    keychain::Error error;
    keychain::deletePassword(std::string{k_package}, std::string{k_service}, std::string{k_key},
                             error);
}

} // namespace

bool TokenStore::load()
{
    std::string refresh = read_refresh_token();
    if (refresh.empty())
        return false;

    std::lock_guard lock(mutex_);
    refresh_token_ = std::move(refresh);
    access_token_.clear();
    expires_at_ = 0;
    return true;
}

void TokenStore::store(const Tokens &tokens)
{
    std::lock_guard lock(mutex_);
    access_token_ = tokens.access_token;
    if (!tokens.refresh_token.empty())
        refresh_token_ = tokens.refresh_token;

    const std::int64_t lifetime = tokens.expires_in > 0 ? tokens.expires_in : k_default_lifetime;
    expires_at_ = now_seconds() + lifetime - k_expiry_slack;

    if (!refresh_token_.empty())
        write_refresh_token(refresh_token_);
}

void TokenStore::clear()
{
    {
        std::lock_guard lock(mutex_);
        access_token_.clear();
        refresh_token_.clear();
        expires_at_ = 0;
    }
    erase_refresh_token();
}

bool TokenStore::ensure_fresh()
{
    {
        std::lock_guard lock(mutex_);
        if (!access_token_.empty() && now_seconds() < expires_at_)
            return true;
    }
    return refresh();
}

bool TokenStore::refresh()
{
    std::lock_guard refresh_lock(refresh_mutex_);

    std::string refresh_token;
    {
        std::lock_guard lock(mutex_);
        if (!access_token_.empty() && now_seconds() < expires_at_)
            return true;
        refresh_token = refresh_token_;
    }
    if (refresh_token.empty())
        return false;

    auto tokens = refresh_access_token(refresh_token, config::client_id);
    if (!tokens)
        return false;

    store(*tokens);
    return true;
}

std::string TokenStore::access_token() const
{
    std::lock_guard lock(mutex_);
    return access_token_;
}

} // namespace slidal::tidal
