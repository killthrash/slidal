#include "auth.h"
#include "config.h"
#include "request.h"

#include <ada.h>
#include <keychain/keychain.h>

#include <cstdint>
#include <mutex>

namespace slidal::last_fm
{

namespace
{

std::mutex session_mutex;
std::string invalid_session;

std::string read_session()
{
    keychain::Error error;
    auto key = keychain::getPassword(config::credential_package, config::credential_service,
                                     config::credential_key, error);
    return error ? std::string{} : key;
}

}

std::string playback_session()
{
    std::lock_guard lock(session_mutex);
    auto key = read_session();
    return key == invalid_session ? std::string{} : key;
}

bool unlink_account()
{
    std::lock_guard lock(session_mutex);
    keychain::Error error;
    keychain::deletePassword(config::credential_package, config::credential_service,
                             config::credential_key, error);
    return !error || error.type == keychain::ErrorType::NotFound;
}

std::string authorization_url(std::string_view state)
{
    ada::url_search_params callback_params;
    callback_params.append("state", state);
    ada::url_search_params params;
    params.append("api_key", config::api_key);
    params.append("cb", std::string{config::callback_url} + "?" + callback_params.to_string());
    return std::string{config::authorize_endpoint} + "?" + params.to_string();
}

std::string callback_token(std::string_view url, std::string_view state)
{
    const auto parsed = ada::parse<ada::url_aggregator>(url);
    if (!parsed || state.empty())
        return {};

    ada::url_search_params params{parsed->get_search()};
    const auto states = params.get_all("state");
    const auto tokens = params.get_all("token");
    if (states.size() != 1 || states.front() != state || tokens.size() != 1)
        return {};

    const auto &token = tokens.front();
    if (token.empty() || token.size() > config::max_callback_token_length ||
        token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") !=
            std::string_view::npos)
        return {};
    return std::string{token};
}

LinkResult link_account(const std::string &token)
{
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    long status = 0;
    if (!request(parser, root, {{"method", "auth.getSession"}, {"token", token}}, false, status))
        return LinkResult::failed;

    std::int64_t code = 0;
    if (root["error"].get_int64().get(code) == simdjson::SUCCESS) {
        if (code == 4 || code == 15)
            return LinkResult::expired;
        return LinkResult::failed;
    }

    if (status != 200)
        return LinkResult::failed;

    std::string_view key;
    if (root["session"]["key"].get_string().get(key) != simdjson::SUCCESS || key.empty())
        return LinkResult::failed;

    keychain::Error error;
    std::lock_guard lock(session_mutex);
    keychain::setPassword(config::credential_package, config::credential_service,
                          config::credential_key, std::string{key}, error);
    if (error)
        return LinkResult::storage_failed;
    invalid_session.clear();
    return LinkResult::linked;
}

bool invalidate_session(std::string_view key)
{
    std::lock_guard lock(session_mutex);
    if (read_session() != key)
        return false;
    invalid_session = key;
    keychain::Error error;
    keychain::deletePassword(config::credential_package, config::credential_service,
                             config::credential_key, error);
    return true;
}

}
