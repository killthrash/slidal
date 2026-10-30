#include "collaboration.h"

#include "json.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>

namespace slidal::tidal {

std::string collaborator_share_body(std::string_view playlist_id, std::string_view expires_at)
{
    return json::emit([&](json::Writer &writer) {
        writer.obj("data", [&](json::Writer &data) {
            data.kv("type", "shares");
            data.obj("attributes", [&](json::Writer &attributes) {
                attributes.kv("role", "COLLABORATOR");
                attributes.arr("accessModes", [](json::Writer &modes) { modes.item("VOUCHER"); });
                attributes.kv("expiresAt", expires_at);
                attributes.kv("maxUses", 1);
            });
            data.obj("relationships", [&](json::Writer &relationships) {
                relationships.obj("sharedResources", [&](json::Writer &shared) {
                    shared.arr("data", [&](json::Writer &resources) {
                        resources.obj_item([&](json::Writer &reference) {
                            reference.kv("type", "playlists");
                            reference.kv("id", playlist_id);
                        });
                    });
                });
            });
        });
    });
}

std::string saved_share_body(std::string_view share_id)
{
    return json::emit([&](json::Writer &writer) {
        writer.obj("data", [&](json::Writer &data) {
            data.kv("type", "savedShares");
            data.obj("relationships", [&](json::Writer &relationships) {
                relationships.obj("share", [&](json::Writer &share) {
                    share.obj("data", [&](json::Writer &reference) {
                        reference.kv("type", "shares");
                        reference.kv("id", share_id);
                    });
                });
            });
        });
    });
}

std::string share_expiry_iso(int days)
{
    const auto expiry = std::chrono::floor<std::chrono::seconds>(
        std::chrono::system_clock::now()
        + std::chrono::hours{24 * std::clamp(days, 1, 365)});
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", expiry);
}

std::string playlist_invite_link(std::string_view playlist_id, std::string_view code)
{
    return "https://tidal.com/playlist/" + std::string{playlist_id} + "/invite?code="
           + std::string{code};
}

std::string extract_invite_code(std::string_view text)
{
    const auto is_uuid_at = [&](std::size_t start)
    {
        if (start + 36 > text.size())
            return false;
        for (std::size_t offset = 0; offset < 36; ++offset) {
            const char character = text[start + offset];
            if (offset == 8 || offset == 13 || offset == 18 || offset == 23) {
                if (character != '-')
                    return false;
            } else if (!((character >= '0' && character <= '9')
                         || (character >= 'a' && character <= 'f')
                         || (character >= 'A' && character <= 'F'))) {
                return false;
            }
        }
        return true;
    };

    for (std::size_t start = 0; start + 5 <= text.size(); ++start) {
        if (text.compare(start, 5, "code=") == 0 && is_uuid_at(start + 5))
            return std::string{text.substr(start + 5, 36)};
    }

    std::string last;
    for (std::size_t start = 0; start + 36 <= text.size(); ++start) {
        if (!is_uuid_at(start))
            continue;
        last = std::string{text.substr(start, 36)};
        start += 35;
    }
    if (!last.empty())
        return last;

    std::size_t begin = 0;
    std::size_t end   = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string{text.substr(begin, end - begin)};
}

} // namespace slidal::tidal
