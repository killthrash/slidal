#pragma once

#include <simdjson.h>

#include <cstdio>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace slidal::tidal::json {

[[nodiscard]] inline std::string escape_json(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size() + 8);
    for (const char c : raw) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(c));
                out += buffer;
            } else {
                out += c;
            }
        }
    }
    return out;
}

[[nodiscard]] inline std::optional<simdjson::dom::element> field(simdjson::dom::element object,
                                                                 std::string_view key)
{
    simdjson::dom::element value;
    if (object[key].get(value) == simdjson::SUCCESS)
        return value;
    return std::nullopt;
}

[[nodiscard]] inline std::string str(simdjson::dom::element object, std::string_view key,
                                     std::string_view fallback = {})
{
    if (auto value = field(object, key)) {
        std::string_view text;
        if (value->get_string().get(text) == simdjson::SUCCESS)
            return std::string{text};
    }
    return std::string{fallback};
}

[[nodiscard]] inline std::int64_t integer(simdjson::dom::element object, std::string_view key,
                                          std::int64_t fallback = 0)
{
    if (auto value = field(object, key)) {
        std::int64_t number = 0;
        if (value->get_int64().get(number) == simdjson::SUCCESS)
            return number;
        double real = 0;
        if (value->get_double().get(real) == simdjson::SUCCESS)
            return static_cast<std::int64_t>(real);
    }
    return fallback;
}

[[nodiscard]] inline bool boolean(simdjson::dom::element object, std::string_view key,
                                  bool fallback = false)
{
    if (auto value = field(object, key)) {
        bool result = false;
        if (value->get_bool().get(result) == simdjson::SUCCESS)
            return result;
    }
    return fallback;
}

[[nodiscard]] inline std::optional<simdjson::dom::array> array(simdjson::dom::element object,
                                                               std::string_view key)
{
    if (auto value = field(object, key)) {
        simdjson::dom::array items;
        if (value->get_array().get(items) == simdjson::SUCCESS)
            return items;
    }
    return std::nullopt;
}

[[nodiscard]] inline std::optional<simdjson::dom::element> first(simdjson::dom::array items)
{
    for (auto item : items)
        return item;
    return std::nullopt;
}

} // namespace slidal::tidal::json
