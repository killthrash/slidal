#pragma once

#include "client.h"

namespace slidal::tidal
{
struct FeedActivity {
    std::string id, target, title, description, album_type, artists, timestamp, artwork;
    bool mix{}, inbox{}, unread{};
};

struct ActivityPageData {
    std::vector<FeedActivity> items;
    std::string cursor, seen_through_token;
};

void fetch_activity_page(TidalClient &client, bool inbox, std::string cursor,
                         std::function<void(ActivityPageData)> ready,
                         std::function<void(const Error &)> failed);

void mark_activity_seen(TidalClient &client, std::string_view feed_token, std::string_view inbox_token,
                        std::function<void()> done, std::function<void(const Error &)> failed);
}
