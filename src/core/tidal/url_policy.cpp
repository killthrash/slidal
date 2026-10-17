#include "url_policy.h"

namespace slidal::tidal {

bool is_trusted_tidal_url(const ada::url_aggregator &url)
{
    if (url.get_protocol() != "https:")
        return false;
    const std::string_view host = url.get_hostname();
    return host == "tidal.com" || host.ends_with(".tidal.com");
}

std::optional<std::string> resolve_media_url(std::string_view base, std::string_view reference)
{
    const auto validate = [](const auto &parsed) -> std::optional<std::string> {
        if (parsed && is_trusted_tidal_url(*parsed))
            return std::string{parsed->get_href()};
        return std::nullopt;
    };
    if (base.empty())
        return validate(ada::parse<ada::url_aggregator>(reference));
    auto base_url = ada::parse<ada::url_aggregator>(base);
    if (!base_url)
        return std::nullopt;
    return validate(ada::parse<ada::url_aggregator>(reference, &*base_url));
}

bool same_origin_path(const ada::url_aggregator &a, const ada::url_aggregator &b)
{
    return a.get_protocol() == b.get_protocol()
        && a.get_hostname() == b.get_hostname()
        && a.get_pathname() == b.get_pathname();
}

} // namespace slidal::tidal
