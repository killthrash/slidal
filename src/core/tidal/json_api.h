#pragma once

#include "json.h"

#include <simdjson.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace slidal::tidal {

using IncludedMap = std::unordered_map<std::string, simdjson::dom::element>;

[[nodiscard]] IncludedMap build_included_map(simdjson::dom::element root);

[[nodiscard]] std::optional<simdjson::dom::element> resolve(const IncludedMap &map,
                                                            std::string_view type,
                                                            std::string_view id);

[[nodiscard]] std::optional<simdjson::dom::element> relationship_first(simdjson::dom::element resource,
                                                                       std::string_view relationship,
                                                                       const IncludedMap &map);

[[nodiscard]] std::string relationship_reference_id(simdjson::dom::element resource,
                                                    std::string_view relationship);

[[nodiscard]] std::string artwork_files_href(simdjson::dom::element artwork_resource);

[[nodiscard]] std::string artwork_id(simdjson::dom::element resource,
                                     std::string_view relationship,
                                     const IncludedMap &map);

[[nodiscard]] std::string cover_url(std::string_view id, int size);

[[nodiscard]] int iso_duration_seconds(std::string_view iso);

} // namespace slidal::tidal
