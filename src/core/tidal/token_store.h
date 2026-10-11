#pragma once

#include "auth.h"

#include <cstdint>
#include <mutex>
#include <string>

namespace slidal::tidal {

class TokenStore {
public:
    [[nodiscard]] bool load();
    void store(const Tokens &tokens);
    void clear();

    [[nodiscard]] bool ensure_fresh();
    [[nodiscard]] bool refresh();

    [[nodiscard]] std::string access_token() const;

private:
    mutable std::mutex mutex_;
    std::mutex refresh_mutex_;
    std::string access_token_;
    std::string refresh_token_;
    std::int64_t expires_at_{0};
};

} // namespace slidal::tidal
