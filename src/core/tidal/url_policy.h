#pragma once

#include <ada.h>

#include <optional>
#include <string>
#include <string_view>

namespace slidal::tidal {

[[nodiscard]] bool is_trusted_tidal_url(const ada::url_aggregator &url);

[[nodiscard]] std::optional<std::string> resolve_media_url(std::string_view base,
                                                            std::string_view reference);

[[nodiscard]] bool same_origin_path(const ada::url_aggregator &a, const ada::url_aggregator &b);

} // namespace slidal::tidal
