#include "json_api.h"
#include "url_policy.h"

#include <ada.h>
#include <algorithm>

namespace slidal::tidal {

IncludedMap build_included_map(simdjson::dom::element root)
{
    IncludedMap map;
    if (auto included = json::array(root, "included")) {
        for (auto item : *included) {
            const std::string type = json::str(item, "type");
            const std::string id   = json::str(item, "id");
            if (!type.empty() && !id.empty())
                map.emplace(type + ':' + id, item);
        }
    }
    return map;
}

std::optional<simdjson::dom::element> resolve(const IncludedMap &map, std::string_view type,
                                              std::string_view id)
{
    const auto found = map.find(std::string{type} + ':' + std::string{id});
    if (found == map.end())
        return std::nullopt;
    return found->second;
}

std::optional<simdjson::dom::element> relationship_first(simdjson::dom::element resource,
                                                         std::string_view relationship,
                                                         const IncludedMap &map)
{
    const auto relationships = json::field(resource, "relationships");
    if (!relationships)
        return std::nullopt;
    const auto relation = json::field(*relationships, relationship);
    if (!relation)
        return std::nullopt;
    const auto data = json::array(*relation, "data");
    if (!data)
        return std::nullopt;
    const auto reference = json::first(*data);
    if (!reference)
        return std::nullopt;
    return resolve(map, json::str(*reference, "type"), json::str(*reference, "id"));
}

std::string relationship_reference_id(simdjson::dom::element resource,
                                      std::string_view relationship)
{
    const auto relationships = json::field(resource, "relationships");
    if (!relationships)
        return {};
    const auto relation = json::field(*relationships, relationship);
    if (!relation)
        return {};
    const auto data = json::array(*relation, "data");
    if (!data)
        return {};
    const auto reference = json::first(*data);
    if (!reference)
        return {};
    return json::str(*reference, "id");
}

std::string artwork_files_href(simdjson::dom::element artwork_resource)
{
    const auto attributes = json::field(artwork_resource, "attributes");
    if (!attributes)
        return {};
    const auto files = json::array(*attributes, "files");
    if (!files)
        return {};

    std::string first_href;
    for (auto file : *files) {
        const std::string href = json::str(file, "href");
        if (href.empty())
            continue;
        if (first_href.empty())
            first_href = href;
        if (const auto meta = json::field(file, "meta"); meta && json::integer(*meta, "width") == 160)
            return href;
    }
    return first_href;
}

std::string artwork_id(simdjson::dom::element resource, std::string_view relationship,
                       const IncludedMap &map)
{
    std::string reference_id;
    if (const auto relationships = json::field(resource, "relationships")) {
        if (const auto relation = json::field(*relationships, relationship)) {
            if (const auto data = json::array(*relation, "data")) {
                if (const auto reference = json::first(*data))
                    reference_id = json::str(*reference, "id");
            }
        }
    }

    if (const auto artwork = relationship_first(resource, relationship, map)) {
        const std::string href = artwork_files_href(*artwork);
        if (!href.empty()) {
            auto parsed = ada::parse<ada::url_aggregator>(href);
            if (parsed) {
                constexpr std::string_view prefix = "/images/";
                const std::string_view path = parsed->get_pathname();
                if (parsed->get_hostname() == "resources.tidal.com" && path.starts_with(prefix)) {
                    const auto last_slash = path.rfind('/');
                    if (last_slash != std::string_view::npos && last_slash > prefix.size()) {
                        std::string id{path.substr(prefix.size(), last_slash - prefix.size())};
                        std::replace(id.begin(), id.end(), '/', '-');
                        if (!id.empty())
                            return id;
                    }
                } else if (is_trusted_tidal_url(*parsed)) {
                    return href;
                }
            }
        }
    }

    return reference_id;
}

std::string cover_url(std::string_view id, int size)
{
    if (id.empty())
        return {};

    if (ada::can_parse(id)) {
        auto url = ada::parse<ada::url_aggregator>(id);
        if (!url || !is_trusted_tidal_url(*url))
            return {};
        return std::string{id};
    }

    if (id.find("://") != std::string_view::npos)
        return {};

    std::string path{id};
    std::replace(path.begin(), path.end(), '-', '/');
    return "https://resources.tidal.com/images/" + path + "/" + std::to_string(size) + "x" +
           std::to_string(size) + ".jpg";
}

int iso_duration_seconds(std::string_view iso)
{
    if (iso.size() < 2 || iso[0] != 'P' || iso[1] != 'T')
        return 0;

    int hours = 0, minutes = 0, seconds = 0;
    std::size_t index = 2;
    while (index < iso.size()) {
        int value = 0;
        bool digits = false;
        while (index < iso.size() && iso[index] >= '0' && iso[index] <= '9') {
            value = value * 10 + (iso[index] - '0');
            ++index;
            digits = true;
        }
        if (!digits || index >= iso.size())
            break;

        switch (iso[index++]) {
        case 'H': hours = value; break;
        case 'M': minutes = value; break;
        case 'S': seconds = value; break;
        default: break;
        }
    }
    return hours * 3600 + minutes * 60 + seconds;
}

} // namespace slidal::tidal
