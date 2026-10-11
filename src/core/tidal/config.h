#pragma once

#include <string_view>

namespace slidal::tidal::config {

inline constexpr std::string_view client_id       = "mhPVJJEBNRzVjr2p";
inline constexpr std::string_view redirect_uri    = "tidal://login/auth";
inline constexpr std::string_view scope           = "r_usr w_usr";
inline constexpr std::string_view client_version  = "2026.7.22";

inline constexpr std::string_view user_agent =
    "Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) TIDAL/1.16.2-beta "
    "Chrome/148.0.7778.218 Electron/42.3.3 Safari/537.36";

inline constexpr std::string_view authorize_endpoint = "https://login.tidal.com/authorize";
inline constexpr std::string_view token_endpoint     = "https://auth.tidal.com/v1/oauth2/token";
inline constexpr std::string_view profile_endpoint   = "https://login.tidal.com/oauth2/me";

} // namespace slidal::tidal::config
