#pragma once

#include <string>
#include <string_view>

namespace slidal::last_fm
{

enum class LinkResult {
    linked,
    expired,
    storage_failed,
    failed,
};

[[nodiscard]] std::string authorization_url(std::string_view state);
[[nodiscard]] std::string callback_token(std::string_view url, std::string_view state);
[[nodiscard]] LinkResult link_account(const std::string &token);

[[nodiscard]] std::string playback_session();
[[nodiscard]] bool unlink_account();
[[nodiscard]] bool invalidate_session(std::string_view key);

}
