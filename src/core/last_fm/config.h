#pragma once

#include <chrono>
#include <cstddef>
#include <string_view>

namespace slidal::last_fm::config
{

inline constexpr auto api_key = "3a28bbe4b3dd8645b84ffaa28f4d33ac";
inline constexpr auto api_secret = "994ca7c08d50284921d291690f6ae341";
inline constexpr auto api_endpoint = "https://ws.audioscrobbler.com/2.0/";
inline constexpr std::string_view authorize_endpoint = "https://www.last.fm/api/auth";
inline constexpr std::string_view callback_url = "https://desktop.tidal.com/lastfmcallback.html";
inline constexpr std::size_t max_callback_token_length = 256;

inline constexpr auto credential_package = "slidal";
inline constexpr auto credential_service = "slidal";
inline constexpr auto credential_key = "last_fm_session";

inline constexpr auto connect_timeout = std::chrono::seconds{5};
inline constexpr auto request_timeout = std::chrono::seconds{10};
inline constexpr auto retry_delay = std::chrono::seconds{30};
inline constexpr auto queue_filename = "last-fm-scrobbles";
inline constexpr int minimum_track_seconds = 30;
inline constexpr auto maximum_scrobble_threshold = std::chrono::minutes{4};

}
