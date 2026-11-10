#include "core/hash.h"
#include "core/audio/stream_source.h"
#include "core/audio/dash_stream.h"
#include "core/audio/fmp4_demux.h"
#include "core/tidal/auth.h"
#include "core/tidal/client.h"
#include "core/tidal/collaboration.h"
#include "core/tidal/models.h"
#include "core/tidal/playback.h"
#include "core/tidal/routes.h"
#include "core/tidal/token_store.h"
#include "core/tidal/url_policy.h"
#include "core/tidal/lyrics.h"
#include "core/image/image_store.h"
#include "core/text_collation.h"
#include "core/video/frame_swizzle.h"
#include "core/video/video_engine.h"

#include <ada.h>
#include <cpr/cpr.h>
#include <pugixml.hpp>
#include <simdjson.h>

#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <algorithm>
#include <array>
#include <map>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace slidal::tidal;

namespace {

constexpr int k_probe_row_size = 80;

std::string fetch(const TokenStore &tokens, const Route &route,
                  const std::vector<std::pair<std::string, std::string>> &params)
{
    cpr::Url url{std::string{route.base} + std::string{route.path}};
    cpr::Parameters p;
    for (const auto &[key, value] : params)
        p.Add({key, value});
    cpr::Header headers{{"Accept", std::string{route.accept}},
                        {"User-Agent", "slidal-probe/1.0"},
                        {"Authorization", "Bearer " + tokens.access_token()}};
    const auto response = cpr::Get(url, p, headers);
    if (response.status_code != 200) {
        std::printf("HTTP %ld: %s\n", response.status_code, response.text.c_str());
        return {};
    }
    return response.text;
}

struct MutationResult {
    long status{0};
    std::string body;
};

enum class verb { post, patch, del };

MutationResult mutate(const TokenStore &tokens, verb method, const Route &route,
                      const std::string &body)
{
    cpr::Url url{std::string{route.base} + std::string{route.path}};
    cpr::Header headers{{"Accept", std::string{route.accept}},
                        {"User-Agent", "slidal-probe/1.0"},
                        {"Authorization", "Bearer " + tokens.access_token()}};
    for (const auto &[key, value] : route.extra_headers)
        headers[key] = value;
    if (!body.empty()) {
        headers["Content-Type"]    = std::string{routes::jsonapi_accept};
        headers["Idempotency-Key"] = generate_uuid();
    }
    cpr::Body payload{body};

    cpr::Response response;
    switch (method) {
    case verb::post: response = cpr::Post(url, headers, payload); break;
    case verb::patch: response = cpr::Patch(url, headers, payload); break;
    case verb::del: response = cpr::Delete(url, headers, payload); break;
    }
    return {response.status_code, response.text};
}

struct ShareReply {
    long status{0};
    std::string body;
    std::optional<PlaylistShare> share;
};

std::optional<PlaylistShare> parse_share_body(const std::string &body)
{
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return std::nullopt;
    return parse_playlist_share(root);
}

std::optional<std::vector<PlaylistCollaborator>> parse_collaborators_body(const std::string &body)
{
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return std::nullopt;
    return parse_collaborators(root);
}

std::optional<std::vector<std::string>> parse_item_ids_body(const std::string &body)
{
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS || !root.is_object())
        return std::nullopt;

    std::vector<std::string> ids;
    if (const auto data = json::array(root, "data")) {
        for (auto entry : *data) {
            if (const auto meta = json::field(entry, "meta")) {
                std::string item_id = json::str(*meta, "itemId");
                if (!item_id.empty())
                    ids.push_back(std::move(item_id));
            }
        }
    }
    return ids;
}

ShareReply create_collaborator_share(const TokenStore &tokens, std::string_view playlist_id,
                                     int days)
{
    const std::string body =
        collaborator_share_body(playlist_id, share_expiry_iso(days));

    const MutationResult result = mutate(tokens, verb::post, routes::shares(), body);
    return {result.status, result.body, parse_share_body(result.body)};
}

ShareReply resolve_share(const TokenStore &tokens, std::string_view code)
{
    const std::string body =
        fetch(tokens, routes::shares(),
              {{"filter[code]", std::string{code}}, {"include", "sharedResources"}});
    return {body.empty() ? 0 : 200, body, parse_share_body(body)};
}

bool revoke_share(const TokenStore &tokens, std::string_view id)
{
    const MutationResult result = mutate(tokens, verb::del, routes::share(id), "");
    std::printf("DELETE shares/%s -> HTTP %ld\n%s\n", std::string{id}.c_str(), result.status,
                result.body.c_str());
    return result.status / 100 == 2;
}

} // namespace

int probe_playlists()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::user_playlists(),
                                   {{"collectionView", "FOLDERS"},
                                    {"sort", "-lastModifiedAt"},
                                    {"include", "items.coverArt, items.owners, items.ownerProfiles"}});

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    if (const auto snapshot = parse_library(root)) {
        for (const auto &playlist : snapshot->playlists)
            std::printf("playlist %-40s added=%lld modified=%lld cover='%s' owner='%s' artist_id=%d\n",
                        playlist.title.c_str(), static_cast<long long>(playlist.added_at),
                        static_cast<long long>(playlist.last_modified_at),
                        cover_url(playlist.cover, 160).c_str(), playlist.owner_name.c_str(),
                        playlist.owner_artist_id);
        for (const auto &folder : snapshot->folders)
            std::printf("folder   %-40s added=%lld modified=%lld items=%d\n", folder.name.c_str(),
                        static_cast<long long>(folder.added_at),
                        static_cast<long long>(folder.last_modified_at), folder.number_of_items);
    }
    return 0;
}

int probe_playlist_videos(const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Params params = {
        {"include", "items, items.artists, items.albums, items.albums.coverArt, items.thumbnailArt"},
    };
    int page = 0;
    std::map<std::string, int> type_counts;
    std::string cursor;
    std::string first_video;
    for (;;) {
        Params page_params = params;
        if (!cursor.empty())
            page_params.emplace_back("page[cursor]", cursor);
        const std::string body = fetch(tokens, routes::playlist_items(playlist_id), page_params);
        if (body.empty())
            return 1;
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        if (parser.parse(body).get(root) != simdjson::SUCCESS) {
            std::printf("parse failed on page %d\n", page);
            return 1;
        }
        ++page;
        if (const auto data = json::array(root, "data")) {
            for (auto entry : *data) {
                const std::string type = json::str(entry, "type");
                ++type_counts[type];
                if (type == "videos" && first_video.empty()) {
                    const IncludedMap included = build_included_map(root);
                    const auto resource = resolve(included, "videos", json::str(entry, "id"));
                    std::printf("--- video entry (page %d) ---\n%s\n", page,
                                resource ? "resolved in included" : "NOT in included");
                    const auto meta = json::field(entry, "meta");
                    std::printf("meta: %s\n",
                                meta ? "present" : "MISSING");
                    std::printf("entry id=%s\n", json::str(entry, "id").c_str());
                    first_video = json::str(entry, "id");
                }
            }
        }
        cursor = next_page_cursor(root);
        if (cursor.empty())
            break;
    }
    std::printf("pages=%d\n", page);
    for (const auto &[type, count] : type_counts)
        std::printf("  %s: %d\n", type.c_str(), count);
    return 0;
}

int probe_playlist_items_parse(const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Params params = {
        {"include", "items, items.artists, items.albums, items.albums.coverArt, items.thumbnailArt"},
    };
    std::string cursor;
    int videos = 0;
    int tracks = 0;
    for (;;) {
        Params page_params = params;
        if (!cursor.empty())
            page_params.emplace_back("page[cursor]", cursor);
        const std::string body = fetch(tokens, routes::playlist_items(playlist_id), page_params);
        if (body.empty())
            return 1;
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        if (parser.parse(body).get(root) != simdjson::SUCCESS) {
            std::printf("parse failed\n");
            return 1;
        }
        const auto parsed = parse_playlist_items(root);
        if (!parsed) {
            std::printf("parse_playlist_items failed\n");
            return 1;
        }
        for (const auto &track : parsed->tracks) {
            if (track.is_video) {
                ++videos;
                std::printf("video id=%d title='%s %s' dur=%ds cover=%d artists=%zu "
                            "album='%s' item='%s'\n",
                            track.id, track.title.c_str(), track.version.c_str(),
                            track.duration, static_cast<int>(track.cover.size()),
                            track.artists.size(), track.album.c_str(), track.item_id.c_str());
                const std::string url = cover_url(track.cover, k_probe_row_size);
                std::printf("  cover_url=%s\n", url.c_str());
            } else {
                ++tracks;
            }
        }
        cursor = parsed->next_cursor;
        if (cursor.empty())
            break;
    }
    std::printf("parsed tracks=%d videos=%d\n", tracks, videos);
    return 0;
}

int probe_collection_sort_check()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    int failures = 0;

    const std::string album_body = fetch(
        tokens, routes::user_albums(), {{"include", "items, items.coverArt, items.artists"}});
    simdjson::dom::parser album_parser;
    simdjson::dom::element album_root;
    if (album_parser.parse(album_body).get(album_root) != simdjson::SUCCESS) {
        std::printf("album parse failed\n");
        return 1;
    }
    if (const auto page = parse_collection_albums(album_root)) {
        std::printf("albums=%zu\n", page->cards.size());
        for (std::size_t index = 0; index < page->cards.size(); ++index) {
            const auto &card = page->cards[index];
            if (card.added_at <= 0) {
                std::printf("FAIL: album %s has no addedAt\n", card.title.c_str());
                ++failures;
            }
            if (index < 5)
                std::printf("album %-40s added=%lld release='%s' artists=%zu\n", card.title.c_str(),
                            static_cast<long long>(card.added_at), card.release_date.c_str(),
                            card.artist_names.size());
        }
    }

    const std::string artist_body =
        fetch(tokens, routes::user_artists(), {{"include", "items, items.profileArt"}});
    simdjson::dom::parser artist_parser;
    simdjson::dom::element artist_root;
    if (artist_parser.parse(artist_body).get(artist_root) != simdjson::SUCCESS) {
        std::printf("artist parse failed\n");
        return 1;
    }
    if (const auto page = parse_collection_artists(artist_root)) {
        std::printf("artists=%zu\n", page->cards.size());
        for (std::size_t index = 0; index < page->cards.size(); ++index) {
            const auto &card = page->cards[index];
            if (card.added_at <= 0) {
                std::printf("FAIL: artist %s has no addedAt\n", card.title.c_str());
                ++failures;
            }
            if (index < 5)
                std::printf("artist %-40s added=%lld\n", card.title.c_str(),
                            static_cast<long long>(card.added_at));
        }
    }

    std::printf("collection-sort-check: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_artist_raw(const std::string &artist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::artist(artist_id),
                                   {{"include", "profileArt"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_user_playlists_raw()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::user_playlists(),
                                   {{"collectionView", "FOLDERS"},
                                    {"sort", "-lastModifiedAt"},
                                    {"include", "items.coverArt, items.owners, items.ownerProfiles"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_folder_raw(const std::string &folder_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::folder_items(folder_id),
                                   {{"include", "items.coverArt, items.owners, items.ownerProfiles"},
                                    {"sort", "-lastModifiedAt"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

long timed_get(cpr::Session &session, const std::string &url, const cpr::Parameters &params,
               const TokenStore &tokens, std::string &body)
{
    session.RemoveContent();
    session.SetUrl(cpr::Url{url});
    session.SetHeader(cpr::Header{{"Accept", std::string{routes::jsonapi_accept}},
                                  {"User-Agent", "slidal-probe/1.0"},
                                  {"Authorization", "Bearer " + tokens.access_token()}});
    session.SetParameters(params);
    session.SetTimeout(cpr::Timeout{30000});

    const auto start = std::chrono::steady_clock::now();
    const cpr::Response response = session.Get();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    body = std::move(response.text);
    if (response.status_code != 200)
        std::printf("  HTTP %ld: %s\n", response.status_code, body.substr(0, 300).c_str());
    return static_cast<long>(elapsed.count());
}

int probe_search_timing(const std::string &query)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    struct Variant {
        const char *label;
        std::string path;
        std::vector<std::pair<std::string, std::string>> params;
    };

    const std::string suggestions_url = std::string{routes::openapi_base} + "searchSuggestions";
    const std::string results_url     = std::string{routes::openapi_base} + "searchResults";

    std::vector<Variant> variants = {
        {"sugg full (app)",
         suggestions_url,
         {{"filter[query]", query},
          {"collapseBy", "query"},
          {"include",
           "directHits,directHits.coverArt,directHits.profileArt,directHits.artists,"
           "directHits.albums,directHits.albums.coverArt,directHits.videos,"
           "directHits.videos.thumbnailArt"}}},
        {"sugg covers only",
         suggestions_url,
         {{"filter[query]", query},
          {"collapseBy", "query"},
          {"include",
           "directHits,directHits.coverArt,directHits.profileArt,"
           "directHits.videos.thumbnailArt"}}},
        {"sugg names only",
         suggestions_url,
         {{"filter[query]", query},
          {"collapseBy", "query"},
          {"include", "directHits,directHits.artists,directHits.albums,directHits.albums.coverArt"}}},
        {"sugg bare directHits",
         suggestions_url,
         {{"filter[query]", query}, {"collapseBy", "query"}, {"include", "directHits"}}},
        {"results main (app)",
         results_url,
         {{"filter[query]", query},
          {"include",
           "topHits,topHits.coverArt,topHits.profileArt,"
           "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt,"
           "albums,albums.coverArt,albums.artists"}}},
        {"results main minus topHits",
         results_url,
         {{"filter[query]", query},
          {"include",
           "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt,"
           "albums,albums.coverArt,albums.artists"}}},
        {"results main minus albums.artists",
         results_url,
         {{"filter[query]", query},
          {"include",
           "topHits,topHits.coverArt,topHits.profileArt,"
           "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt,"
           "albums,albums.coverArt"}}},
        {"results tracks only",
         results_url,
         {{"filter[query]", query},
          {"include", "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt"}}},
        {"results shelves (app)",
         results_url,
         {{"filter[query]", query},
          {"include",
           "artists,artists.profileArt,playlists,playlists.coverArt,videos,videos.thumbnailArt"}}},
    };

    cpr::Session session;
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});

    for (int round = 1; round <= 2; ++round) {
        for (const auto &variant : variants) {
            cpr::Parameters params;
            for (const auto &[key, value] : variant.params)
                params.Add(cpr::Parameter{key, value});

            std::string body;
            const long ms = timed_get(session, variant.path, params, tokens, body);
            std::printf("round %d  %-28s %6ld ms  %8zu bytes\n", round, variant.label, ms,
                        body.size());
        }
    }

    const std::string v1_token = tokens.access_token();
    for (const std::string_view base : {"https://api.tidal.com/v1/search",
                                        "https://api.tidal.com/v1/search/inline"}) {
        cpr::Session v1_session;
        v1_session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});
        v1_session.SetHeader(cpr::Header{{"Accept", "application/json"},
                                         {"User-Agent", "slidal-probe/1.0"},
                                         {"Authorization", "Bearer " + v1_token}});
        v1_session.SetUrl(cpr::Url{std::string{base}});
        v1_session.SetParameters(cpr::Parameters{{cpr::Parameter{"query", query},
                                                 cpr::Parameter{"limit", "50"},
                                                 cpr::Parameter{"countryCode", "US"}}});
        v1_session.SetTimeout(cpr::Timeout{30000});

        const auto start = std::chrono::steady_clock::now();
        const cpr::Response response = v1_session.Get();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start);
        std::printf("v1 search %-32s %6ld ms  HTTP %ld  %8zu bytes  top-artists=%s\n", base.data(),
                    static_cast<long>(elapsed.count()), response.status_code, response.text.size(),
                    response.text.find("\"artists\"") != std::string::npos ? "yes" : "no");
    }
    return 0;
}

int probe_v1_search_raw(const std::string &query)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    cpr::Session session;
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});
    session.SetHeader(cpr::Header{{"Accept", "application/json"},
                                  {"User-Agent", "slidal-probe/1.0"},
                                  {"Authorization", "Bearer " + tokens.access_token()}});
    session.SetUrl(cpr::Url{"https://api.tidal.com/v1/search"});
    session.SetParameters(cpr::Parameters{{cpr::Parameter{"query", query},
                                           cpr::Parameter{"limit", "50"},
                                           cpr::Parameter{"countryCode", "US"}}});
    session.SetTimeout(cpr::Timeout{30000});
    const cpr::Response response = session.Get();
    std::printf("HTTP %ld\n%s\n", response.status_code, response.text.c_str());
    return 0;
}

int probe_search_history(const std::string &prefix)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Route route{routes::openapi_base,
                      "searchSuggestions?filter[query]=" + prefix + "&include=history",
                      routes::jsonapi_accept, true, {}};
    const std::string body = fetch(tokens, route, {});
    if (body.empty())
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    std::size_t count = 0;
    if (const auto included = json::array(root, "included")) {
        for (auto item : *included) {
            if (json::str(item, "type") != "searchHistoryEntries")
                continue;
            const auto attributes = json::field(item, "attributes");
            std::printf("%s  %s\n", json::str(item, "id").c_str(),
                        attributes ? json::str(*attributes, "query").c_str() : "?");
            ++count;
        }
    }
    std::printf("%zu entr%s\n", count, count == 1 ? "y" : "ies");
    return 0;
}

int probe_search_history_flow(const std::string &prefix)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    cpr::Session session;
    session.SetHeader(cpr::Header{{"Accept", std::string{routes::jsonapi_accept}},
                                  {"User-Agent", std::string{config::user_agent}},
                                  {"Authorization", "Bearer " + tokens.access_token()}});

    session.SetUrl(cpr::Url{std::string{routes::openapi_base}
                            + "searchSuggestions?filter[query]=" + prefix + "&include=history"});
    const cpr::Response listing = session.Get();
    std::printf("GET suggestions -> HTTP %ld\n", listing.status_code);

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(listing.text).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    std::string first_id;
    if (const auto included = json::array(root, "included")) {
        for (auto item : *included) {
            if (json::str(item, "type") != "searchHistoryEntries")
                continue;
            const auto attributes = json::field(item, "attributes");
            std::printf("%s  %s\n", json::str(item, "id").c_str(),
                        attributes ? json::str(*attributes, "query").c_str() : "?");
            if (first_id.empty())
                first_id = json::str(item, "id");
        }
    }
    if (first_id.empty()) {
        std::printf("no entries\n");
        return 1;
    }

    session.SetUrl(cpr::Url{std::string{routes::openapi_base} + "searchHistoryEntries/"
                            + first_id});
    session.SetBody(cpr::Body{""});
    const cpr::Response response = session.Delete();
    std::printf("DELETE %s -> HTTP %ld\n%s\n", first_id.c_str(), response.status_code,
                response.text.c_str());
    return response.status_code == 200 ? 0 : 1;
}

std::string v1_fetch_raw(const TokenStore &tokens, const std::string &path, bool del)
{
    cpr::Session session;
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});
    session.SetHeader(cpr::Header{{"Accept", "application/json"},
                                  {"User-Agent", "slidal-probe/1.0"},
                                  {"Authorization", "Bearer " + tokens.access_token()}});
    session.SetUrl(cpr::Url{path.rfind("http", 0) == 0 ? path : "https://api.tidal.com/v1/" + path});
    session.SetTimeout(cpr::Timeout{30000});
    const cpr::Response response = del ? session.Delete() : session.Get();
    std::printf("HTTP %ld\n%s\n", response.status_code, response.text.c_str());
    return response.text;
}

int probe_v1_raw(const std::string &path, bool del)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }
    return v1_fetch_raw(tokens, path, del).empty() ? 1 : 0;
}

int probe_raw_path(const std::string &path)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Route route{routes::openapi_base, path, routes::jsonapi_accept, true, {}};
    const std::string body = fetch(tokens, route, {});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_collaborators(const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::playlist_collaborators(playlist_id),
                                   {{"include", "collaborators"}});
    if (body.empty())
        return 1;

    const auto collaborators = parse_collaborators_body(body);
    if (!collaborators) {
        std::printf("parse failed\n");
        return 1;
    }

    std::printf("collaborators=%zu\n", collaborators->size());
    for (const auto &collaborator : *collaborators)
        std::printf("  %s %s\n", collaborator.id.c_str(), collaborator.username.c_str());
    return 0;
}

int probe_share_create(const std::string &playlist_id, int days)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const ShareReply reply = create_collaborator_share(tokens, playlist_id, days);
    std::printf("POST shares -> HTTP %ld\n%s\n", reply.status, reply.body.c_str());
    if (!reply.share) {
        std::printf("parse failed\n");
        return 1;
    }

    std::printf("share id=%s code=%s role=%s expires=%lld\n", reply.share->id.c_str(),
                reply.share->code.c_str(), reply.share->role.c_str(),
                static_cast<long long>(reply.share->expires_at));
    return 0;
}

int probe_share_resolve(const std::string &code)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const ShareReply reply = resolve_share(tokens, code);
    if (reply.body.empty())
        return 1;
    std::printf("%s\n", reply.body.c_str());
    if (!reply.share) {
        std::printf("parse failed\n");
        return 1;
    }

    std::printf("share id=%s playlist=%s role=%s\n", reply.share->id.c_str(),
                reply.share->playlist_id.c_str(), reply.share->role.c_str());
    return 0;
}

int probe_share_delete(const std::string &share_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    return revoke_share(tokens, share_id) ? 0 : 1;
}

int probe_saved_share_create(const std::string &share_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    std::printf("WARNING: this saves the share for the current user\n");
    const MutationResult result =
        mutate(tokens, verb::post, routes::saved_shares(), saved_share_body(share_id));
    std::printf("POST savedShares -> HTTP %ld\n%s\n", result.status, result.body.c_str());
    if (result.status / 100 != 2)
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(result.body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    const auto saved = parse_saved_share(root);
    if (!saved) {
        std::printf("parse failed\n");
        return 1;
    }

    std::printf("saved share id=%s created=%lld\n", saved->id.c_str(),
                static_cast<long long>(saved->created_at));
    return 0;
}

int probe_collaboration_check(const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string before_body = fetch(tokens, routes::playlist_collaborators(playlist_id),
                                          {{"include", "collaborators"}});
    const auto before = parse_collaborators_body(before_body);
    if (!before) {
        std::printf("collaboration-check: cannot read baseline collaborators\n");
        return 1;
    }

    const ShareReply created = create_collaborator_share(tokens, playlist_id, 1);
    std::printf("POST shares -> HTTP %ld\n%s\n", created.status, created.body.c_str());
    if (!created.share) {
        std::printf("collaboration-check: FAILED (create/parse)\n");
        return 1;
    }

    bool resolved_ok = false;
    const ShareReply resolved = resolve_share(tokens, created.share->code);
    if (resolved.share) {
        std::printf("resolved share id=%s playlist=%s role=%s\n", resolved.share->id.c_str(),
                    resolved.share->playlist_id.c_str(), resolved.share->role.c_str());
        resolved_ok = resolved.share->id == created.share->id
                      && (resolved.share->playlist_id.empty()
                          || resolved.share->playlist_id == playlist_id);
    }

    const bool revoked = revoke_share(tokens, created.share->id);

    const std::string after_body = fetch(tokens, routes::playlist_collaborators(playlist_id),
                                         {{"include", "collaborators"}});
    const auto after = parse_collaborators_body(after_body);
    bool unchanged = after && before->size() == after->size();
    if (unchanged) {
        for (const auto &person : *before) {
            const bool found =
                std::any_of(after->begin(), after->end(),
                            [&](const PlaylistCollaborator &candidate)
                            { return candidate.id == person.id; });
            if (!found) {
                unchanged = false;
                break;
            }
        }
    }

    const bool passed = resolved_ok && revoked && unchanged;
    std::printf("collaboration-check: %s\n", passed ? "passed" : "FAILED");
    return passed ? 0 : 1;
}

int probe_playlist_items_check(const std::string &playlist_id, std::string track_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    if (track_id.empty()) {
        const std::string tracks_body = fetch(tokens, routes::user_tracks(), {});
        if (tracks_body.empty())
            return 1;
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        if (parser.parse(tracks_body).get(root) != simdjson::SUCCESS) {
            std::printf("track list parse failed\n");
            return 1;
        }
        if (const auto data = json::array(root, "data")) {
            if (const auto first = json::first(*data))
                track_id = json::str(*first, "id");
        }
        if (track_id.empty()) {
            std::printf("no track available; pass a track id\n");
            return 1;
        }
    }

    const std::string baseline_body = fetch(tokens, routes::playlist_items(playlist_id), {});
    const auto baseline = parse_item_ids_body(baseline_body);
    if (!baseline) {
        std::printf("baseline parse failed\n");
        return 1;
    }
    std::printf("baseline items=%zu track=%s\n", baseline->size(), track_id.c_str());

    const auto add_body = json::emit([&](json::Writer &writer) {
        writer.arr("data", [&](json::Writer &data) {
            data.obj_item([&](json::Writer &entry) {
                entry.kv("type", "tracks");
                entry.kv("id", track_id);
            });
        });
    });
    const MutationResult add =
        mutate(tokens, verb::post, routes::playlist_items(playlist_id), add_body);
    std::printf("POST items -> HTTP %ld\n%s\n", add.status, add.body.c_str());
    if (add.status / 100 != 2)
        return 1;

    simdjson::dom::parser add_parser;
    simdjson::dom::element add_root;
    if (add_parser.parse(add.body).get(add_root) != simdjson::SUCCESS) {
        std::printf("add parse failed\n");
        return 1;
    }

    if (const auto meta = json::field(add_root, "meta")) {
        if (const auto skipped = json::array(*meta, "skipped")) {
            for (auto entry : *skipped) {
                if (json::str(entry, "reason") == "ALREADY_PRESENT") {
                    std::printf("track already present; pass a track that is not in the playlist\n");
                    return 1;
                }
            }
        }
    }

    std::string item_id;
    if (const auto data = json::array(add_root, "data")) {
        if (const auto first = json::first(*data)) {
            if (const auto meta = json::field(*first, "meta"))
                item_id = json::str(*meta, "itemId");
        }
    }
    if (item_id.empty()) {
        std::printf("add response has no itemId\n");
        return 1;
    }

    const std::string skip_body = json::emit([&](json::Writer &writer) {
        writer.obj("meta", [&](json::Writer &meta) { meta.kv("onDuplicates", "SKIP"); });
        writer.arr("data", [&](json::Writer &data) {
            data.obj_item([&](json::Writer &entry) {
                entry.kv("type", "tracks");
                entry.kv("id", track_id);
            });
        });
    });
    const MutationResult skipped_add =
        mutate(tokens, verb::post, routes::playlist_items(playlist_id), skip_body);
    std::printf("POST items (SKIP duplicate) -> HTTP %ld\n%s\n", skipped_add.status,
                skipped_add.body.c_str());

    const auto remove_body = json::emit([&](json::Writer &writer) {
        writer.arr("data", [&](json::Writer &data) {
            data.obj_item([&](json::Writer &entry) {
                entry.kv("type", "tracks");
                entry.kv("id", track_id);
                entry.obj("meta", [&](json::Writer &meta) { meta.kv("itemId", item_id); });
            });
        });
    });
    const MutationResult remove =
        mutate(tokens, verb::del, routes::playlist_items(playlist_id), remove_body);
    std::printf("DELETE items -> HTTP %ld\n%s\n", remove.status, remove.body.c_str());
    if (remove.status / 100 != 2) {
        std::printf("cleanup needed: itemId=%s\n", item_id.c_str());
        return 1;
    }

    const std::string after_body = fetch(tokens, routes::playlist_items(playlist_id), {});
    const auto after = parse_item_ids_body(after_body);
    bool restored = after && after->size() == baseline->size();
    if (restored) {
        for (const auto &id : *after) {
            if (id == item_id) {
                restored = false;
                break;
            }
        }
    }
    if (restored) {
        for (const auto &id : *baseline) {
            const bool found = std::any_of(after->begin(), after->end(),
                                           [&](const std::string &candidate)
                                           { return candidate == id; });
            if (!found) {
                restored = false;
                break;
            }
        }
    }

    std::printf("playlist-items-check: %s\n", restored ? "passed" : "FAILED");
    return restored ? 0 : 1;
}

int probe_collaboration_selftest()
{
    bool ok = true;
    const auto check = [&](bool condition, const char *label)
    {
        if (!condition) {
            std::printf("FAIL %s\n", label);
            ok = false;
        }
    };

    {
        constexpr std::string_view fixture = R"json({"data":{"id":"share-1","type":"shares","attributes":{"code":"code-1","role":"COLLABORATOR","accessModes":["VOUCHER"],"externalLinks":[],"createdAt":"2026-10-27T19:11:12Z","expiresAt":"2026-10-27T20:11:11Z","maxUses":1,"useCount":0}}})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<PlaylistShare> share;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            share = parse_playlist_share(root);
        check(share && share->id == "share-1", "share create id");
        check(share && share->code == "code-1", "share create code");
        check(share && share->role == "COLLABORATOR", "share create role");
        check(share && share->expires_at > share->created_at, "share create expiry");
        check(share && share->max_uses && *share->max_uses == 1, "share create max uses");
    }

    {
        constexpr std::string_view fixture = R"json({"data":[{"id":"share-1","type":"shares","attributes":{"code":"code-1","role":"COLLABORATOR","createdAt":"2026-10-27T19:11:12Z","expiresAt":"2026-10-27T20:11:11Z"},"relationships":{"sharedResources":{"data":[{"id":"playlist-1","type":"playlists"}]}}}]})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<PlaylistShare> share;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            share = parse_playlist_share(root);
        check(share && share->playlist_id == "playlist-1", "share resolve playlist");
    }

    {
        constexpr std::string_view fixture = R"json({"data":[{"id":"user-1","type":"users"},{"id":"user-2","type":"users"}],"included":[{"id":"user-1","type":"users","attributes":{"username":"alice"}}]})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<std::vector<PlaylistCollaborator>> collaborators;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            collaborators = parse_collaborators(root);
        check(collaborators && collaborators->size() == 2, "collaborators size");
        check(collaborators && (*collaborators)[0].username == "alice", "collaborator username");
        check(collaborators && (*collaborators)[1].username.empty(), "collaborator fallback");
    }

    {
        constexpr std::string_view fixture = R"json({"data":{"id":"saved-1","type":"savedShares","attributes":{"createdAt":"2026-10-27T19:11:12Z"}}})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<SavedShare> saved;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            saved = parse_saved_share(root);
        check(saved && saved->id == "saved-1", "saved share id");
        check(saved && saved->created_at > 0, "saved share created");
    }

    {
        constexpr std::string_view fixture = R"json({"links":{}})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<std::vector<PlaylistCollaborator>> collaborators;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            collaborators = parse_collaborators(root);
        check(!collaborators, "missing collaborator relationship is null");
    }

    {
        constexpr std::string_view fixture = R"json({"data":[{"id":"123","type":"tracks","meta":{"itemId":"item-1","addedAt":"2026-10-27T19:11:12Z"}}],"included":[{"id":"123","type":"tracks","attributes":{"title":"Song","duration":"PT3M"}}]})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<PlaylistItemsPage> page;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            page = parse_playlist_items(root);
        check(page && page->tracks.size() == 1, "items page size");
        check(page && page->tracks[0].item_id == "item-1", "items membership id");
        check(page && page->tracks[0].id == 123, "items track id");
    }

    {
        constexpr std::string_view fixture = R"json({"data":[{"id":"123","type":"tracks","meta":{"itemId":"item-2"}}],"meta":{"skipped":[]}})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<PlaylistItemsAddResult> result;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            result = parse_playlist_items_add(root);
        check(result && !result->already_present && !result->not_found, "add clean");
    }

    {
        constexpr std::string_view fixture = R"json({"data":[],"meta":{"skipped":[{"id":"123","type":"tracks","reason":"ALREADY_PRESENT"}]}})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<PlaylistItemsAddResult> result;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            result = parse_playlist_items_add(root);
        check(result && result->already_present, "add already present");
    }

    {
        constexpr std::string_view fixture = R"json({"data":[],"meta":{"skipped":[{"id":"123","type":"tracks","reason":"NOT_FOUND"}]}})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<PlaylistItemsAddResult> result;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            result = parse_playlist_items_add(root);
        check(result && result->not_found, "add not found");
    }

    {
        constexpr std::string_view fixture = R"json({"data":{"id":"playlist-1","type":"playlists","attributes":{"name":"Shared"},"relationships":{"collaborators":{"data":[{"id":"user-1","type":"users"}]},"owners":{"data":[{"id":"owner-1","type":"users"}]}}},"included":[{"id":"user-1","type":"users","attributes":{"username":"alice"}}]})json";
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        std::optional<Playlist> playlist;
        const bool parsed = parser.parse(fixture).get(root) == simdjson::SUCCESS;
        if (parsed)
            playlist = parse_playlist_detail(root);
        check(playlist && playlist->collaborators_visible, "playlist collaborators visible");
        check(playlist && playlist->collaborators.size() == 1, "playlist collaborator count");
        check(playlist && playlist->collaborators[0].username == "alice",
              "playlist collaborator username");
        check(playlist && playlist->owner_id == "owner-1", "playlist owner id");
    }

    {
        constexpr std::string_view code = "9cf41d70-867d-4199-ac75-f000212166aa";
        constexpr std::string_view playlist_id = "26f879db-7b6c-46c4-9f82-9f3f4cc6f94d";
        constexpr std::string_view native_code = "7f77c701-5431-4a6b-8a6e-ce243ba6c083";
        constexpr std::string_view native_link =
            "https://tidal.com/playlist/26f879db-7b6c-46c4-9f82-9f3f4cc6f94d/invite?code=7f77c701-5431-4a6b-8a6e-ce243ba6c083";
        check(extract_invite_code(code) == code, "invite code raw");
        check(extract_invite_code("https://tidal.com/playlist/x?share=9cf41d70-867d-4199-ac75-f000212166aa")
                  == code,
              "invite code url");
        check(extract_invite_code(native_link) == native_code, "invite code native link");
        check(playlist_invite_link(playlist_id, native_code) == native_link, "invite link build");
        check(extract_invite_code("  abc  ") == "abc", "invite code trim");
        check(extract_invite_code("") == "", "invite code empty");
    }

    std::printf("collaboration-selftest: %s\n", ok ? "passed" : "FAILED");
    return ok ? 0 : 1;
}

std::string user_collection_id(const TokenStore &tokens)
{
    const Route route{routes::openapi_base, "userCollectionPlaylists/me", routes::jsonapi_accept, true,
                      {}};
    const std::string body = fetch(tokens, route, {});

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return {};

    simdjson::dom::element data;
    const char *id = nullptr;
    if (root["data"].get(data) != simdjson::SUCCESS
        || data["id"].get_c_str().get(id) != simdjson::SUCCESS)
        return {};
    return std::string{id};
}

int probe_folder_create(const std::string &name)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string collection_id = user_collection_id(tokens);
    if (collection_id.empty()) {
        std::printf("could not resolve userCollectionPlaylists id\n");
        return 1;
    }
    std::printf("resolved userCollectionPlaylists id = %s\n", collection_id.c_str());

    const auto body = json::emit([&](json::Writer &w) {
        w.obj("data", [&](json::Writer &d) {
            d.kv("type", "userCollectionFolders");
            d.obj("attributes", [&](json::Writer &a) {
                a.kv("name", name);
            });
            d.obj("relationships", [&](json::Writer &r) {
                r.obj("userCollection", [&](json::Writer &uc) {
                    uc.obj("data", [&](json::Writer &d2) {
                        d2.kv("type", "userCollectionPlaylists");
                        d2.kv("id", collection_id);
                    });
                });
            });
        });
    });

    const MutationResult result = mutate(tokens, verb::post, routes::folder_create(), body);
    std::printf("POST userCollectionFolders -> HTTP %ld\n%s\n", result.status, result.body.c_str());
    return result.status / 100 == 2 ? 0 : 1;
}

int probe_folder_delete(const std::string &folder_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Route route{routes::openapi_base, "userCollectionFolders/" + folder_id,
                      routes::jsonapi_accept, true, {}};
    const MutationResult result = mutate(tokens, verb::del, route, "");
    std::printf("DELETE userCollectionFolders -> HTTP %ld\n%s\n", result.status,
                result.body.c_str());
    return result.status / 100 == 2 ? 0 : 1;
}

int probe_folder_add(const std::string &folder_id, const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto body = json::emit([&](json::Writer &w) {
        w.arr("data", [&](json::Writer &data) {
            data.obj_item([&](json::Writer &ref) {
                ref.kv("type", "playlists");
                ref.kv("id", playlist_id);
            });
        });
    });
    const MutationResult result = mutate(tokens, verb::post, routes::folder_items(folder_id), body);
    std::printf("POST folder items -> HTTP %ld\n%s\n", result.status, result.body.c_str());
    return result.status / 100 == 2 ? 0 : 1;
}

int probe_playlist_create(const std::string &name)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto body = json::emit([&](json::Writer &w) {
        w.obj("data", [&](json::Writer &d) {
            d.kv("type", "playlists");
            d.obj("attributes", [&](json::Writer &a) {
                a.kv("name", name);
            });
        });
    });
    const MutationResult result = mutate(tokens, verb::post, routes::playlist_create(), body);
    std::printf("POST playlists -> HTTP %ld\n%s\n", result.status, result.body.c_str());
    return result.status / 100 == 2 ? 0 : 1;
}

int probe_playlist_delete(const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const MutationResult result = mutate(tokens, verb::del, routes::playlist(playlist_id), "");
    std::printf("DELETE playlists/%s -> HTTP %ld\n%s\n", playlist_id.c_str(), result.status,
                result.body.c_str());
    return result.status / 100 == 2 ? 0 : 1;
}

int probe_playlist_cover(const std::string &playlist_id, const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::printf("cannot open %s\n", path.c_str());
        return 1;
    }
    const std::string bytes{std::istreambuf_iterator<char>{file},
                            std::istreambuf_iterator<char>{}};
    if (bytes.empty() || bytes.size() > 20000000) {
        std::printf("invalid file size %zu\n", bytes.size());
        return 1;
    }

    const auto hash = slidal::md5_hex(bytes);
    if (!hash) {
        std::printf("md5 failed\n");
        return 1;
    }
    std::printf("file=%zu md5=%s\n", bytes.size(), hash->c_str());

    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto create_body = json::emit([&](json::Writer &w) {
        w.obj("data", [&](json::Writer &d) {
            d.kv("type", "artworks");
            d.obj("attributes", [&](json::Writer &a) {
                a.kv("mediaType", "IMAGE");
                a.obj("sourceFile", [&](json::Writer &s) {
                    s.kv("md5Hash", *hash);
                    s.kv("size", static_cast<std::int64_t>(bytes.size()));
                });
            });
        });
    });

    const MutationResult created = mutate(tokens, verb::post, routes::artwork_create(),
                                          create_body);
    std::printf("POST artworks -> HTTP %ld\n%s\n", created.status, created.body.c_str());
    if (created.status / 100 != 2)
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(created.body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }
    const auto upload = parse_artwork_upload(root);
    if (!upload) {
        std::printf("no upload link\n");
        return 1;
    }

    std::printf("artwork=%s method=%s href=%s\n", upload->id.c_str(), upload->method.c_str(),
                upload->href.c_str());

    cpr::Header upload_headers;
    for (const auto &[key, value] : upload->headers)
        upload_headers[key] = value;
    upload_headers["Content-Type"] = path.ends_with(".png") ? "image/png" : "image/jpeg";
    cpr::Session session;
    session.SetUrl(cpr::Url{upload->href});
    session.SetHeader(upload_headers);
    session.SetBody(cpr::Body{bytes});
    session.SetTimeout(cpr::Timeout{120000});
    const cpr::Response uploaded = upload->method == "PUT" ? session.Put() : session.Post();
    std::printf("upload -> HTTP %ld %s\n", uploaded.status_code,
                uploaded.error.message.c_str());
    if (uploaded.status_code / 100 != 2)
        return 1;

    const cpr::Response status = cpr::Get(
        cpr::Url{std::string{routes::openapi_base} + "artworks/" + upload->id},
        cpr::Header{{"Accept", std::string{routes::jsonapi_accept}},
                    {"User-Agent", "slidal-probe/1.0"},
                    {"Authorization", "Bearer " + tokens.access_token()}});
    std::printf("GET artwork -> HTTP %ld\n%s\n", status.status_code, status.text.c_str());

    const auto attach_body = json::emit([&](json::Writer &w) {
        w.arr("data", [&](json::Writer &data) {
            data.obj_item([&](json::Writer &ref) {
                ref.kv("type", "artworks");
                ref.kv("id", upload->id);
            });
        });
    });
    const MutationResult attached = mutate(tokens, verb::patch,
                                           routes::playlist_cover_art(playlist_id),
                                           attach_body);
    std::printf("PATCH coverArt -> HTTP %ld\n%s\n", attached.status, attached.body.c_str());
    if (attached.status / 100 != 2)
        return 1;

    const std::string playlist = fetch(tokens, routes::playlist(playlist_id),
                                       {{"include", "coverArt"}});
    std::printf("GET playlist ->\n%s\n", playlist.c_str());
    return 0;
}

int probe_folder_remove(const std::string &folder_id, const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto body = json::emit([&](json::Writer &w) {
        w.arr("data", [&](json::Writer &data) {
            data.obj_item([&](json::Writer &ref) {
                ref.kv("type", "playlists");
                ref.kv("id", playlist_id);
            });
        });
    });
    const MutationResult result = mutate(tokens, verb::del, routes::folder_items(folder_id), body);
    std::printf("DELETE folder items -> HTTP %ld\n%s\n", result.status, result.body.c_str());
    return result.status / 100 == 2 ? 0 : 1;
}

std::string extract_data_id(const std::string &body)
{
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return {};
    simdjson::dom::element data;
    const char *id = nullptr;
    if (root["data"].get(data) != simdjson::SUCCESS
        || data["id"].get_c_str().get(id) != simdjson::SUCCESS)
        return {};
    return std::string{id};
}

bool root_listing_contains(const TokenStore &tokens, const std::string &needle_id)
{
    const Route route{routes::openapi_base, "userCollectionPlaylists/me", routes::jsonapi_accept,
                      true, {}};
    const std::string body = fetch(tokens, route, {{"collectionView", "FOLDERS"}});
    return body.find(needle_id) != std::string::npos;
}

int probe_folder_check()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    int failures = 0;

    const Route folders_route{routes::openapi_base, "userCollectionFolders",
                              routes::jsonapi_accept, true, {}};
    const auto folder_items_route = [](const std::string &id) {
        return Route{routes::openapi_base,
                     "userCollectionFolders/" + id + "/relationships/items",
                     routes::jsonapi_accept, true, {}};
    };
    const auto folder_route = [](const std::string &id) {
        return Route{routes::openapi_base, "userCollectionFolders/" + id, routes::jsonapi_accept,
                     true, {}};
    };

    const Route fi_collection{routes::openapi_base, "folderItems", routes::jsonapi_accept, true, {}};
    const auto breadcrumb_route = [](const std::string &id) {
        return Route{routes::openapi_base, "folderItems/" + id + "/relationships/breadcrumb",
                     routes::jsonapi_accept, true, {}};
    };

    const auto make_folder = [&](const std::string &name) -> std::string {
        const std::string collection_id = user_collection_id(tokens);
        const auto body = json::emit([&](json::Writer &w) {
            w.obj("data", [&](json::Writer &d) {
                d.kv("type", "userCollectionFolders");
                d.obj("attributes", [&](json::Writer &a) { a.kv("name", name); });
                d.obj("relationships", [&](json::Writer &r) {
                    r.obj("userCollection", [&](json::Writer &uc) {
                        uc.obj("data", [&](json::Writer &d2) {
                            d2.kv("type", "userCollectionPlaylists");
                            d2.kv("id", collection_id);
                        });
                    });
                });
            });
        });
        const MutationResult result = mutate(tokens, verb::post, folders_route, body);
        const std::string id = extract_data_id(result.body);
        std::printf("create %s -> HTTP %ld id=%s\n", name.c_str(), result.status, id.c_str());
        return id;
    };
    const auto delete_folder = [&](const std::string &id) {
        const MutationResult result =
            mutate(tokens, verb::del,
                   Route{routes::openapi_base, "userCollectionFolders/" + id,
                         routes::jsonapi_accept, true, {}},
                   "");
        std::printf("delete folder %s -> HTTP %ld\n", id.c_str(), result.status);
    };

    const std::string stamp = std::to_string(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now()
                                                             .time_since_epoch())
            .count());
    const std::string a_id = make_folder("slidal-probe-A-" + stamp);
    const std::string b_id = make_folder("slidal-probe-B-" + stamp);
    if (a_id.empty() || b_id.empty()) {
        std::printf("setup failed\n");
        return 1;
    }

    // 1. Nest A into B via /folderItems
    const auto nest_body = [&](const std::string &folder, const std::string &parent) {
        return json::emit([&](json::Writer &w) {
            w.obj("data", [&](json::Writer &d) {
                d.kv("type", "folderItems");
                d.obj("relationships", [&](json::Writer &r) {
                    r.obj("parent", [&](json::Writer &p) {
                        p.obj("data", [&](json::Writer &d2) {
                            d2.kv("type", "folders");
                            d2.kv("id", parent);
                        });
                    });
                    r.obj("subject", [&](json::Writer &s) {
                        s.obj("data", [&](json::Writer &d2) {
                            d2.kv("type", "folders");
                            d2.kv("id", folder);
                        });
                    });
                });
            });
        });
    };
    const MutationResult nest = mutate(tokens, verb::post, fi_collection, nest_body(a_id, b_id));
    std::printf("1. POST /folderItems (A into B) -> HTTP %ld\n%s\n", nest.status,
                nest.body.substr(0, 400).c_str());
    if (nest.status / 100 != 2)
        ++failures;

    // 2. Parent listing contains A; root listing does not (move, not copy)
    const std::string b_items = fetch(tokens, folder_items_route(b_id), {});
    std::printf("2. B items contain A: %s\n", b_items.find(a_id) != std::string::npos ? "yes" : "NO");
    if (b_items.find(a_id) == std::string::npos)
        ++failures;
    std::printf("   root listing: A present=%s B present=%s\n",
                root_listing_contains(tokens, a_id) ? "yes" : "no",
                root_listing_contains(tokens, b_id) ? "yes" : "no");
    if (root_listing_contains(tokens, a_id))
        ++failures;

    // 3. Junction lookup via /folderItems?filter[parent.id]
    const std::string junctions =
        fetch(tokens, fi_collection, {{"filter[parent.id]", b_id}, {"includeLinkage", "subject"}});
    std::printf("3. /folderItems?filter[parent.id]=B -> HTTP 200? %s first 600:\n%.600s\n",
                junctions.empty() ? "no" : "yes", junctions.c_str());

    // 4. Breadcrumb with folder id as path id
    const std::string crumb = fetch(tokens, breadcrumb_route(a_id), {});
    std::printf("4. breadcrumb(A folder id) -> %s\n%.600s\n", crumb.empty() ? "FAILED" : "ok",
                crumb.c_str());

    // 5. Full tree listing
    const std::string tree = fetch(tokens, fi_collection,
                                   {{"filter[subject.owners.id]", "me"}, {"include", "subject"}});
    std::printf("5. /folderItems?filter[subject.owners.id]=me&include=subject -> %s, contains A: "
                "%s, contains junction data: %.200s\n",
                tree.empty() ? "FAILED" : "ok",
                tree.find(a_id) != std::string::npos ? "yes" : "no", "");

    // 6. Rename via PATCH
    const auto patch_body = json::emit([&](json::Writer &w) {
        w.obj("data", [&](json::Writer &d) {
            d.kv("type", "userCollectionFolders");
            d.kv("id", a_id);
            d.obj("attributes", [&](json::Writer &a) { a.kv("name", "slidal-probe-A-renamed"); });
        });
    });
    const MutationResult renamed = mutate(tokens, verb::patch, folder_route(a_id), patch_body);
    std::printf("6. PATCH rename -> HTTP %ld\n", renamed.status);
    if (renamed.status / 100 != 2)
        ++failures;

    // 7. Delete parent folder B (contains A): are children promoted to root?
    const std::string c_id = make_folder("slidal-probe-C-" + stamp);
    if (!c_id.empty()) {
        const MutationResult nest_c = mutate(tokens, verb::post, fi_collection, nest_body(c_id, b_id));
        std::printf("7. nest C into B -> HTTP %ld\n", nest_c.status);
        delete_folder(b_id);
        std::printf("   after delete B: A at root=%s C at root=%s B present=%s\n",
                    root_listing_contains(tokens, a_id) ? "yes" : "no",
                    root_listing_contains(tokens, c_id) ? "yes" : "no",
                    root_listing_contains(tokens, b_id) ? "yes" : "no");
        delete_folder(c_id);
    }
    delete_folder(a_id);
    std::printf("folder-check: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}

int probe_playlist_raw(const std::string &playlist_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::playlist(playlist_id),
                                   {{"include", "coverArt,owners,ownerProfiles"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_me_user_raw()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::me_user(), {{"include", "artist"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_lyrics_v2_raw(const std::string &track_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body =
        fetch(tokens, routes::track_lyrics(track_id), {{"include", "lyrics"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_lyrics_parse(const std::string &track_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body =
        fetch(tokens, routes::track_lyrics(track_id), {{"include", "lyrics"}});
    if (body.empty())
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    const Lyrics lyrics = parse_lyrics_response(root);
    std::printf("rtl=%d lines=%zu\n", lyrics.right_to_left ? 1 : 0, lyrics.lines.size());
    for (const LyricLine &line : lyrics.lines)
        std::printf("%8lldms gap=%d '%s'\n", static_cast<long long>(line.time_ms),
                    line.is_gap ? 1 : 0, line.text.c_str());
    return 0;
}

int probe_playback_raw(const std::string &track_id, const std::string &quality)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Route route = routes::playback_info(track_id, quality);
    cpr::Header headers{{"Accept", std::string{route.accept}},
                        {"User-Agent", std::string{config::user_agent}},
                        {"Authorization", "Bearer " + tokens.access_token()}};
    for (const auto &[key, value] : route.extra_headers)
        headers[key] = value;

    cpr::Session session;
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});
    session.SetUrl(cpr::Url{std::string{route.base} + std::string{route.path}});
    session.SetHeader(headers);
    session.SetParameters(cpr::Parameters{{"audioquality", quality},
                                          {"playbackmode", "STREAM"},
                                          {"assetpresentation", "FULL"}});
    session.SetTimeout(cpr::Timeout{30000});
    const auto response = session.Get();
    if (response.status_code != 200) {
        std::printf("HTTP %ld: %s\n", response.status_code, response.text.c_str());
        return 1;
    }
    if (response.error.code != cpr::ErrorCode::OK) {
        std::printf("transport: %s\n", response.error.message.c_str());
        return 1;
    }

    const std::string body = response.text;
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_playback_parse(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::printf("cannot open %s\n", path.c_str());
        return 1;
    }
    const std::string body{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};

    const auto resolved = parse_playback_info(body);
    if (!resolved) {
        std::printf("parse failed\n");
        return 1;
    }

    std::printf("url=%s\n", resolved->url.c_str());
    std::printf("bit_depth=%d sample_rate=%d bitrate=%d duration_ms=%llu segments=%zu starts=%zu\n",
                resolved->bit_depth, resolved->sample_rate, resolved->bitrate,
                static_cast<unsigned long long>(resolved->dash_duration_ms),
                resolved->dash_segments.size(), resolved->dash_segment_starts_ms.size());

    const std::size_t media_offset =
        resolved->dash_segments.size() - resolved->dash_segment_starts_ms.size();
    for (std::size_t index = 0; index < resolved->dash_segments.size(); ++index) {
        if (index < media_offset) {
            std::printf("[%zu] init %s\n", index, resolved->dash_segments[index].c_str());
            continue;
        }
        const std::uint64_t start = resolved->dash_segment_starts_ms[index - media_offset];
        std::printf("[%zu] %llums %s\n", index, static_cast<unsigned long long>(start),
                    resolved->dash_segments[index].c_str());
    }
    return 0;
}

int probe_stream_check(const std::string &track_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body =
        fetch(tokens, routes::playback_info(track_id, "HI_RES_LOSSLESS"),
              {{"audioquality", "HI_RES_LOSSLESS"},
               {"playbackmode", "STREAM"},
               {"assetpresentation", "FULL"}});
    if (body.empty())
        return 1;

    const auto resolved = parse_playback_info(body);
    if (!resolved) {
        std::printf("parse failed\n");
        return 1;
    }
    if (resolved->is_dash()) {
        std::printf("track resolves to DASH; pick one with a single-file manifest\n");
        return 1;
    }

    slidal::audio::HttpStream stream(resolved->url, resolved->key, resolved->iv,
                                     resolved->encrypted);
    std::array<unsigned char, 4> magic{};
    if (stream.read_at(0, magic.data(), magic.size()) != magic.size()
        || std::memcmp(magic.data(), "fLaC", magic.size()) != 0) {
        std::printf("header read failed (failed=%d error='%s')\n", stream.failed() ? 1 : 0,
                    stream.error().c_str());
        return 1;
    }

    std::this_thread::sleep_for(std::chrono::seconds(2));
    const std::uint64_t fetched = stream.fetched_bytes();
    const std::uint64_t total = stream.total_size();
    std::printf("idle read-ahead: fetched=%llu total=%llu\n",
                static_cast<unsigned long long>(fetched),
                static_cast<unsigned long long>(total));
    constexpr std::uint64_t k_max_idle_fetch = 12ull * 1024 * 1024;
    if (total == 0 || fetched > k_max_idle_fetch) {
        std::printf("read-ahead cap not enforced\n");
        return 1;
    }

    std::vector<unsigned char> chunk(64 * 1024);
    std::uint64_t offset = 0;
    while (offset < total) {
        const std::uint64_t want = std::min<std::uint64_t>(chunk.size(), total - offset);
        const std::size_t got =
            stream.read_at(offset, chunk.data(), static_cast<std::size_t>(want));
        if (got == 0) {
            std::printf("read stalled at %llu/%llu (failed=%d error='%s')\n",
                        static_cast<unsigned long long>(offset),
                        static_cast<unsigned long long>(total), stream.failed() ? 1 : 0,
                        stream.error().c_str());
            return 1;
        }
        offset += got;
    }

    if (stream.read_at(total, chunk.data(), 1) != 0) {
        std::printf("read past end returned data\n");
        return 1;
    }

    stream.reposition(total / 2);
    if (stream.read_at(total / 2, chunk.data(), 4096) != 4096) {
        std::printf("mid-file read failed (failed=%d error='%s')\n", stream.failed() ? 1 : 0,
                    stream.error().c_str());
        return 1;
    }

    stream.reposition(0);
    if (stream.read_at(0, magic.data(), magic.size()) != magic.size()
        || std::memcmp(magic.data(), "fLaC", magic.size()) != 0) {
        std::printf("rewind read failed (failed=%d error='%s')\n", stream.failed() ? 1 : 0,
                    stream.error().c_str());
        return 1;
    }

    std::printf("stream-check: OK total=%llu fetched=%llu\n",
                static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(stream.fetched_bytes()));
    return 0;
}

struct VideoManifest {
    std::string raw;
    std::string link;
    std::string presentation;
    std::string preview_reason;
    std::string drm_system;
    std::string license_url;
    std::string certificate_url;
    std::size_t init_data_count{0};
};

std::optional<VideoManifest> parse_probe_video_manifest(const std::string &body)
{
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return std::nullopt;

    VideoManifest manifest;
    manifest.raw = body;
    if (const auto data = json::field(root, "data")) {
        if (const auto attributes = json::field(*data, "attributes")) {
            if (const auto link = json::field(*attributes, "link"))
                manifest.link = json::str(*link, "href");
            manifest.presentation = json::str(*attributes, "videoPresentation");
            manifest.preview_reason = json::str(*attributes, "previewReason");
            if (const auto drm = json::field(*attributes, "drmData")) {
                manifest.drm_system = json::str(*drm, "drmSystem");
                manifest.license_url = json::str(*drm, "licenseUrl");
                manifest.certificate_url = json::str(*drm, "certificateUrl");
                if (const auto init = json::array(*drm, "initData"))
                    manifest.init_data_count = init->size();
            }
        }
    }
    return manifest;
}

void collect_boxes(std::string_view data, int depth, std::set<std::string> &types)
{
    constexpr std::string_view containers[] = {"moov", "trak", "mdia", "minf", "stbl",
                                               "moof", "traf", "sinf", "schi", "edts",
                                               "mvex", "tref", "ipro"};
    std::size_t offset = 0;
    while (offset + 8 <= data.size()) {
        const std::uint32_t size = (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset])) << 24)
            | (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 1])) << 16)
            | (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 2])) << 8)
            | static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 3]));
        std::string_view type = data.substr(offset + 4, 4);
        if (size < 8 || offset + size > data.size()) {
            types.emplace(std::string{type});
            return;
        }
        types.emplace(std::string{type});
        if (depth > 0 && std::find(std::begin(containers), std::end(containers), type)
                            != std::end(containers))
            collect_boxes(data.substr(offset + 8, size - 8), depth - 1, types);
        offset += size;
    }
}

std::string download_segment(const std::string &url, const std::filesystem::path &path)
{
    const auto response = cpr::Get(cpr::Url{url}, cpr::Timeout{60000});
    if (response.status_code != 200)
        return std::format("HTTP {} {}", response.status_code, response.error.message);

    std::ofstream file(path, std::ios::binary);
    file.write(response.text.data(), static_cast<std::streamsize>(response.text.size()));
    std::printf("saved %s (%zu bytes)\n", path.string().c_str(), response.text.size());
    return {};
}

std::string quoted_attribute(std::string_view line, std::string_view name)
{
    const std::string token = std::string{name} + "=\"";
    const auto start = line.find(token);
    if (start == std::string_view::npos)
        return {};
    const auto value_start = start + token.size();
    const auto end = line.find('"', value_start);
    if (end == std::string_view::npos)
        return {};
    return std::string{line.substr(value_start, end - value_start)};
}

std::vector<std::string> hls_lines(std::string_view playlist)
{
    std::vector<std::string> lines;
    for (std::size_t pos = 0; pos < playlist.size();) {
        auto end = playlist.find('\n', pos);
        if (end == std::string_view::npos)
            end = playlist.size();
        std::string_view line = playlist.substr(pos, end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.remove_suffix(1);
        lines.emplace_back(line);
        pos = end + 1;
    }
    return lines;
}

std::string fetch_hls_playlist(const std::string &url)
{
    const auto response = cpr::Get(cpr::Url{url}, cpr::Timeout{30000});
    if (response.status_code != 200) {
        std::printf("playlist fetch -> HTTP %ld\n%s\n", response.status_code,
                    response.text.substr(0, 1000).c_str());
        return {};
    }
    return response.text;
}

std::optional<VideoManifest> probe_video_manifests(const TokenStore &tokens,
                                                   const std::string &video_id)
{
    std::optional<VideoManifest> playback_manifest;
    std::optional<VideoManifest> download_manifest;
    for (const std::string_view usage : {"PLAYBACK", "DOWNLOAD"}) {
        const std::string body =
            fetch(tokens, routes::video_manifest(video_id),
                  {{"uriScheme", "HTTPS"}, {"usage", std::string{usage}}});
        if (body.empty()) {
            std::printf("%s manifest: HTTP error (see above)\n", usage.data());
            continue;
        }
        const auto manifest = parse_probe_video_manifest(body);
        if (!manifest) {
            std::printf("%s manifest: parse failed\n%s\n", usage.data(), body.c_str());
            continue;
        }
        if (usage == "PLAYBACK")
            playback_manifest = manifest;
        else
            download_manifest = manifest;

        std::printf("%s manifest: presentation=%s preview='%s' link='%s'\n", usage.data(),
                    manifest->presentation.c_str(), manifest->preview_reason.c_str(),
                    manifest->link.c_str());
        if (manifest->drm_system.empty()) {
            std::printf("%s manifest: no drmData -> server says no DRM\n", usage.data());
        } else {
            std::printf("%s manifest: drm=%s license='%s' certificate='%s' initData=%zu\n",
                        usage.data(), manifest->drm_system.c_str(), manifest->license_url.c_str(),
                        manifest->certificate_url.c_str(), manifest->init_data_count);
        }
    }

    if (download_manifest)
        return download_manifest;
    return playback_manifest;
}

std::string video_title(const TokenStore &tokens, const std::string &video_id)
{
    const std::string body = fetch(tokens, routes::video(video_id), {});
    if (body.empty())
        return {};
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return {};
    if (const auto data = json::field(root, "data"))
        if (const auto attributes = json::field(*data, "attributes"))
            return json::str(*attributes, "title");
    return {};
}

int probe_video_poc(const std::string &video_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    std::printf("video %s title='%s'\n", video_id.c_str(),
                video_title(tokens, video_id).c_str());

    const auto picked = probe_video_manifests(tokens, video_id);
    if (!picked || picked->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }
    const VideoManifest *manifest = &*picked;

    const auto link_response = cpr::Get(cpr::Url{manifest->link}, cpr::Timeout{30000});
    const std::string content_type =
        link_response.header.count("Content-Type") ? link_response.header.at("Content-Type")
                                                   : std::string{};
    std::printf("manifest fetch -> HTTP %ld type='%s' bytes=%zu\n", link_response.status_code,
                content_type.c_str(), link_response.text.size());
    if (link_response.status_code != 200) {
        std::printf("%s\n", link_response.text.substr(0, 2000).c_str());
        return 1;
    }
    const std::string &mpd = link_response.text;

    std::string init_url_text;
    std::string media_url_text;
    std::set<std::string> key_methods;
    std::set<std::string> protection_schemes;

    if (mpd.find("#EXTM3U") != std::string::npos) {
        std::string playlist = mpd;
        if (mpd.find("#EXT-X-STREAM-INF") != std::string::npos) {
            const auto lines = hls_lines(mpd);
            std::string variant_url;
            for (std::size_t index = 0; index < lines.size(); ++index) {
                if (lines[index].starts_with("#EXT-X-STREAM-INF") && index + 1 < lines.size()) {
                    std::printf("master variant: %s\n", lines[index].c_str());
                    variant_url = lines[index + 1];
                    break;
                }
            }
            if (variant_url.empty()) {
                std::printf("master playlist has no variant\n");
                return 1;
            }
            playlist = fetch_hls_playlist(variant_url);
            if (playlist.empty())
                return 1;
        }

        for (const auto &line : hls_lines(playlist)) {
            if (line.starts_with("#EXT-X-KEY")) {
                const std::string method = quoted_attribute(line, "METHOD");
                if (!method.empty())
                    key_methods.emplace(method);
                std::printf("key: %s\n", line.c_str());
            } else if (line.starts_with("#EXT-X-MAP")) {
                init_url_text = quoted_attribute(line, "URI");
            } else if (!line.empty() && !line.starts_with('#') && media_url_text.empty()) {
                media_url_text = line;
            }
        }
        std::printf("hls: init='%s' first-media='%s'\n", init_url_text.c_str(),
                    media_url_text.c_str());
    } else {
        pugi::xml_document document;
        const pugi::xml_parse_result parsed = document.load_buffer(mpd.data(), mpd.size());
        if (!parsed) {
            std::printf("manifest is neither HLS nor XML; first 1500 bytes:\n%s\n",
                        mpd.substr(0, 1500).c_str());
            return 0;
        }

        for (const pugi::xpath_node &entry : document.select_nodes(
                 "//*[local-name()='ContentProtection']")) {
            protection_schemes.emplace(entry.node().attribute("schemeIdUri").as_string());
        }
        if (protection_schemes.empty()) {
            std::printf("mpd: no ContentProtection -> cleartext DASH\n");
        } else {
            std::printf("mpd: ContentProtection schemes:");
            for (const auto &scheme : protection_schemes)
                std::printf(" '%s'", scheme.c_str());
            std::printf("\n");
        }

        const pugi::xpath_node representation = document.select_node(
            "//*[local-name()='Representation'][*[local-name()='SegmentTemplate']]");
        if (!representation) {
            std::printf("mpd: no Representation with SegmentTemplate\n");
            return 0;
        }
        const pugi::xml_node template_node =
            representation.node().child("SegmentTemplate");
        const std::string media = template_node.attribute("media").as_string();
        const std::string initialization = template_node.attribute("initialization").as_string();
        std::printf("representation bandwidth=%s init='%s' media='%s'\n",
                    representation.node().attribute("bandwidth").as_string(),
                    initialization.c_str(), media.c_str());
        if (media.empty() || initialization.empty())
            return 0;

        std::string media_sample = media;
        const auto number_token = media_sample.find("$Number$");
        if (number_token != std::string::npos)
            media_sample.replace(number_token, 8, "1");
        init_url_text = initialization;
        media_url_text = media_sample;
    }

    if (init_url_text.empty() && media_url_text.empty()) {
        std::printf("no init/media segment urls found\n");
        return 0;
    }

    const std::filesystem::path out_dir = "build/probe-video";
    std::filesystem::create_directories(out_dir);

    std::set<std::string> init_types;
    std::string init_bytes;
    const auto looks_like_mp4 = [](const std::string &data)
    {
        if (data.size() < 8)
            return false;
        const std::uint32_t size = (static_cast<std::uint32_t>(static_cast<unsigned char>(data[0])) << 24)
            | (static_cast<std::uint32_t>(static_cast<unsigned char>(data[1])) << 16)
            | (static_cast<std::uint32_t>(static_cast<unsigned char>(data[2])) << 8)
            | static_cast<std::uint32_t>(static_cast<unsigned char>(data[3]));
        for (const char c : std::string_view{data}.substr(4, 4)) {
            if (c < 0x20 || c > 0x7e)
                return false;
        }
        return size >= 8;
    };
    if (!init_url_text.empty()) {
        const auto resolved_init = resolve_media_url("", init_url_text);
        if (!resolved_init) {
            std::printf("init segment url rejected by url policy\n");
            return 1;
        }
        const auto init_path = out_dir / (video_id + "-init.m4s");
        if (const std::string error = download_segment(*resolved_init, init_path);
            !error.empty()) {
            std::printf("init download failed: %s\n", error.c_str());
            return 1;
        }
        std::ifstream init_file(init_path, std::ios::binary);
        init_bytes.assign(std::istreambuf_iterator<char>{init_file},
                          std::istreambuf_iterator<char>{});
        if (looks_like_mp4(init_bytes)) {
            collect_boxes(init_bytes, 6, init_types);
            std::printf("init boxes:");
            for (const auto &type : init_types)
                std::printf(" %s", type.c_str());
            std::printf("\n");
        }
    }

    const auto resolved_media = resolve_media_url("", media_url_text);
    if (!resolved_media) {
        std::printf("media segment url rejected by url policy\n");
        return 1;
    }
    const auto media_path = out_dir / (video_id + "-seg1.m4s");
    if (const std::string error = download_segment(*resolved_media, media_path); !error.empty()) {
        std::printf("media download failed: %s\n", error.c_str());
        return 1;
    }
    std::ifstream media_file(media_path, std::ios::binary);
    const std::string media_bytes{std::istreambuf_iterator<char>{media_file},
                                  std::istreambuf_iterator<char>{}};
    std::set<std::string> media_types;
    const bool media_is_mp4 = looks_like_mp4(media_bytes);
    if (media_is_mp4)
        collect_boxes(media_bytes, 6, media_types);
    if (!media_types.empty())
        std::printf("segment boxes:");
    for (const auto &type : media_types)
        std::printf(" %s", type.c_str());
    if (!media_types.empty())
        std::printf("\n");

    std::size_t ts_sync_packets = 0;
    std::size_t ts_total_packets = 0;
    if (init_types.empty() && !media_is_mp4) {
        for (std::size_t offset = 0; offset + 188 <= media_bytes.size(); offset += 188) {
            ++ts_total_packets;
            if (static_cast<unsigned char>(media_bytes[offset]) == 0x47)
                ++ts_sync_packets;
        }
        std::printf("mpeg-ts: %zu/%zu packets with 0x47 sync byte, %zu bytes\n",
                    ts_sync_packets, ts_total_packets, media_bytes.size());
    }

    const bool encrypted_boxes =
        init_types.count("tenc") || init_types.count("encv") || media_types.count("tenc")
        || media_types.count("encv");
    const bool clear_video_codec =
        init_types.count("avc1") || init_types.count("hvc1") || init_types.count("av01")
        || init_types.count("dvh1");
    const bool is_mpeg_ts = init_types.empty() && !media_is_mp4 && ts_total_packets > 0
        && ts_sync_packets == ts_total_packets;
    const bool clear_keys =
        key_methods.empty() || (key_methods.size() == 1 && *key_methods.begin() == "NONE");

    std::printf("verdict: drmData=%s manifest-protection=%zu schemes hls-keys=%zu "
                "sample-encryption=%s clear-codec=%s mpeg-ts=%s -> %s\n",
                manifest->drm_system.empty() ? "absent" : manifest->drm_system.c_str(),
                protection_schemes.size(), key_methods.size(), encrypted_boxes ? "yes" : "no",
                clear_video_codec ? "yes" : "no", is_mpeg_ts ? "yes" : "no",
                (manifest->drm_system.empty() && protection_schemes.empty() && clear_keys
                 && !encrypted_boxes && (clear_video_codec || is_mpeg_ts))
                    ? "plain download works, no decryption needed"
                    : "decryption work required");
    return 0;
}

int probe_video_save(const std::string &video_id, const std::string &output_path)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto manifest = probe_video_manifests(tokens, video_id);
    if (!manifest || manifest->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }
    if (!manifest->drm_system.empty()) {
        std::printf("drm=%s present; saving DRM-protected video is not supported\n",
                    manifest->drm_system.c_str());
        return 1;
    }

    const std::string master = fetch_hls_playlist(manifest->link);
    if (master.empty() || master.find("#EXTM3U") == std::string::npos) {
        std::printf("manifest is not HLS; save supports HLS playlists only\n");
        return 1;
    }

    std::string playlist = master;
    if (master.find("#EXT-X-STREAM-INF") != std::string::npos) {
        std::string variant_url;
        const auto lines = hls_lines(master);
        for (std::size_t index = 0; index < lines.size(); ++index) {
            if (lines[index].starts_with("#EXT-X-STREAM-INF") && index + 1 < lines.size()) {
                std::printf("variant: %s\n", lines[index].c_str());
                variant_url = lines[index + 1];
                break;
            }
        }
        if (variant_url.empty()) {
            std::printf("master playlist has no variant\n");
            return 1;
        }
        playlist = fetch_hls_playlist(variant_url);
        if (playlist.empty())
            return 1;
    }

    std::string init_url;
    std::vector<std::string> segments;
    for (const auto &line : hls_lines(playlist)) {
        if (line.starts_with("#EXT-X-KEY") && quoted_attribute(line, "METHOD") != "NONE") {
            std::printf("encrypted playlist: %s\n", line.c_str());
            return 1;
        }
        if (line.starts_with("#EXT-X-MAP"))
            init_url = quoted_attribute(line, "URI");
        else if (!line.empty() && !line.starts_with('#'))
            segments.push_back(line);
    }
    if (segments.empty()) {
        std::printf("no segments in playlist\n");
        return 1;
    }

    std::ofstream out(output_path, std::ios::binary);
    if (!out) {
        std::printf("cannot open %s\n", output_path.c_str());
        return 1;
    }

    std::size_t total = 0;
    const auto append = [&](const std::string &url) -> bool
    {
        const auto resolved = resolve_media_url("", url);
        if (!resolved)
            return false;
        const auto response = cpr::Get(cpr::Url{*resolved}, cpr::Timeout{60000});
        if (response.status_code != 200)
            return false;
        out.write(response.text.data(), static_cast<std::streamsize>(response.text.size()));
        total += response.text.size();
        return true;
    };

    if (!init_url.empty() && !append(init_url)) {
        std::printf("init segment failed\n");
        return 1;
    }

    std::size_t saved = 0;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        if (!append(segments[index])) {
            std::printf("segment %zu failed: %s\n", index, segments[index].substr(0, 120).c_str());
            out.close();
            return 1;
        }
        ++saved;
        if (saved % 25 == 0)
            std::printf("saved %zu/%zu segments (%.1f MB)\n", saved, segments.size(),
                        static_cast<double>(total) / 1048576.0);
    }
    out.close();
    std::printf("done: %zu segments, %.1f MB -> %s\n", saved,
                static_cast<double>(total) / 1048576.0, output_path.c_str());
    return 0;
}

struct VideoScanCase {
    std::string id;
    std::string title;
    std::string drm;
    std::string presentation;
    std::string preview_reason;
    std::string manifest_kind;
    std::string protection;
    std::string keys;
};

std::string classify_video_manifest(const std::string &body)
{
    if (body.find("#EXTM3U") != std::string::npos)
        return "HLS";
    pugi::xml_document document;
    if (document.load_buffer(body.data(), body.size()))
        return "DASH";
    if (!body.empty() && (body.front() == '{' || body.front() == '['))
        return "JSON";
    return body.empty() ? "FETCH-FAILED" : "UNKNOWN";
}

std::string hls_key_methods(const std::string &playlist)
{
    std::set<std::string> methods;
    for (const auto &line : hls_lines(playlist)) {
        if (line.starts_with("#EXT-X-KEY") || line.starts_with("#EXT-X-SESSION-KEY"))
            methods.emplace(quoted_attribute(line, "METHOD"));
    }
    std::string joined;
    for (const auto &method : methods) {
        if (!joined.empty())
            joined += ",";
        joined += method;
    }
    return joined;
}

std::string dash_protection_schemes(const std::string &mpd)
{
    pugi::xml_document document;
    if (!document.load_buffer(mpd.data(), mpd.size()))
        return {};
    std::set<std::string> schemes;
    for (const pugi::xpath_node &entry :
         document.select_nodes("//*[local-name()='ContentProtection']"))
        schemes.emplace(entry.node().attribute("schemeIdUri").as_string());
    std::string joined;
    for (const auto &scheme : schemes) {
        if (!joined.empty())
            joined += ",";
        joined += scheme;
    }
    return joined;
}

int probe_video_scan(int max_videos, const std::vector<std::string> &queries)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    std::vector<std::pair<std::string, std::string>> videos;
    std::set<std::string> seen;
    simdjson::dom::parser parser;

    for (const auto &query : queries) {
        const std::string search_body =
            fetch(tokens, routes::search_results(),
                  {{"filter[query]", query},
                   {"deviceType", "DESKTOP"},
                   {"systemType", "DESKTOP"},
                   {"clientVersion", std::string{config::client_version}}});
        if (search_body.empty())
            continue;

        simdjson::dom::element search_root;
        if (parser.parse(search_body).get(search_root) != simdjson::SUCCESS)
            continue;
        std::string search_id;
        if (const auto data = json::array(search_root, "data")) {
            if (const auto first = json::first(*data))
                search_id = json::str(*first, "id");
        }
        if (search_id.empty())
            continue;
        const std::string videos_body = fetch(
                tokens,
                Route{routes::openapi_base,
                      "searchResults/" + search_id + "/relationships/videos",
                      routes::jsonapi_accept, true},
                {{"include", "videos"},
                 {"deviceType", "DESKTOP"},
                 {"systemType", "DESKTOP"},
                 {"clientVersion", std::string{config::client_version}}});
            simdjson::dom::element videos_root;
            if (parser.parse(videos_body).get(videos_root) != simdjson::SUCCESS)
                continue;
            if (const auto page = json::array(videos_root, "data")) {
                for (auto entry : *page) {
                    const std::string id = json::str(entry, "id");
                    if (!id.empty() && seen.insert(id).second)
                        videos.emplace_back(id, "");
                }
            }
            if (const auto included = json::array(videos_root, "included")) {
                for (auto entry : *included) {
                    const std::string id = json::str(entry, "id");
                    for (auto &video : videos) {
                        if (video.first == id && video.second.empty()) {
                            if (const auto attributes = json::field(entry, "attributes"))
                                video.second = json::str(*attributes, "title");
                        }
                    }
                }
            }

        std::printf("query '%s' -> %zu ids so far\n", query.c_str(), videos.size());    }

    std::printf("scanning %zu videos (cap %d)\n\n", std::min(videos.size(), static_cast<std::size_t>(max_videos)),
                max_videos);

    std::vector<VideoScanCase> cases;
    for (std::size_t index = 0; index < videos.size() && index < static_cast<std::size_t>(max_videos);
         ++index) {
        VideoScanCase scan;
        scan.id = videos[index].first;
        scan.title = videos[index].second;

        const std::string body = fetch(tokens, routes::video_manifest(scan.id),
                                       {{"uriScheme", "HTTPS"}, {"usage", "PLAYBACK"}});
        const auto manifest = body.empty() ? std::nullopt : parse_probe_video_manifest(body);
        if (manifest) {
            scan.drm = manifest->drm_system;
            scan.presentation = manifest->presentation;
            scan.preview_reason = manifest->preview_reason;

            const std::string manifest_body = manifest->link.empty()
                ? std::string{}
                : [&] {
                      const auto response = cpr::Get(cpr::Url{manifest->link}, cpr::Timeout{30000});
                      return response.status_code == 200 ? response.text : std::string{};
                  }();
            scan.manifest_kind = classify_video_manifest(manifest_body);
            if (scan.manifest_kind == "HLS") {
                std::string playlist = manifest_body;
                if (manifest_body.find("#EXT-X-STREAM-INF") != std::string::npos) {
                    for (std::size_t line_index = 0;
                         line_index + 1 < hls_lines(manifest_body).size(); ++line_index) {
                        const auto lines = hls_lines(manifest_body);
                        if (lines[line_index].starts_with("#EXT-X-STREAM-INF")) {
                            playlist = fetch_hls_playlist(lines[line_index + 1]);
                            break;
                        }
                    }
                }
                scan.keys = hls_key_methods(playlist);
                if (scan.keys.empty())
                    scan.keys = "NONE";
            } else if (scan.manifest_kind == "DASH") {
                scan.protection = dash_protection_schemes(manifest_body);
                if (scan.protection.empty())
                    scan.protection = "none";
            }
        } else {
            scan.manifest_kind = body.empty() ? "MANIFEST-HTTP-ERROR" : "MANIFEST-PARSE-FAILED";
        }

        const Route desktop_video_info{routes::desktop_base,
                                       "videos/" + scan.id + "/playbackinfo", "*/*", true,
                                       {{"x-tidal-token", std::string{config::client_id}},
                                        {"x-tidal-streamingsessionid", generate_uuid()}}};
        cpr::Header headers{{"Accept", std::string{desktop_video_info.accept}},
                            {"User-Agent", std::string{config::user_agent}},
                            {"Authorization", "Bearer " + tokens.access_token()}};
        for (const auto &[key, value] : desktop_video_info.extra_headers)
            headers[key] = value;
        const auto desktop = cpr::Get(
            cpr::Url{std::string{desktop_video_info.base} + std::string{desktop_video_info.path}},
            headers, cpr::Parameters{{"videoquality", "HIGH"},
                                     {"playbackmode", "STREAM"},
                                     {"assetpresentation", "FULL"}});
        std::string desktop_note = std::to_string(desktop.status_code);
        if (desktop.status_code == 200) {
            simdjson::dom::element desktop_root;
            if (parser.parse(desktop.text).get(desktop_root) == simdjson::SUCCESS) {
                const std::string mime = json::str(desktop_root, "manifestMimeType");
                desktop_note += ":" + (mime.empty() ? "?" : mime);
            }
        }

        std::printf("%-12s drm=%-9s pres=%-7s manifest=%-18s prot=%-28s keys=%-10s desktop=%s\n",
                    scan.id.c_str(),
                    scan.drm.empty() ? "none" : scan.drm.c_str(),
                    scan.presentation.c_str(), scan.manifest_kind.c_str(),
                    scan.protection.empty() ? "-" : scan.protection.c_str(),
                    scan.keys.empty() ? "-" : scan.keys.c_str(), desktop_note.c_str());
        std::printf("             '%s' preview='%s'\n", scan.title.c_str(),
                    scan.preview_reason.c_str());
        cases.push_back(scan);
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
    }

    std::printf("\n--- distinct cases ---\n");
    std::set<std::string> distinct;
    for (const auto &scan : cases) {
        const std::string key = "drm=" + (scan.drm.empty() ? std::string{"none"} : scan.drm)
            + " pres=" + scan.presentation + " preview=" + scan.preview_reason
            + " manifest=" + scan.manifest_kind + " prot=" + scan.protection
            + " keys=" + scan.keys;
        if (distinct.insert(key).second)
            std::printf("%s\n", key.c_str());
    }
    return 0;
}

class ProbeEngineNotify : public IMFMediaEngineNotify {
public:
    long ref{1};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify)) {
            *out = static_cast<IMFMediaEngineNotify *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++ref;
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --ref;
        if (left == 0)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR param1, DWORD param2) override
    {
        const char *name = "other";
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_LOADSTART: name = "loadstart"; break;
        case MF_MEDIA_ENGINE_EVENT_PROGRESS: name = "progress"; break;
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: name = "loadedmetadata"; break;
        case MF_MEDIA_ENGINE_EVENT_LOADEDDATA: name = "loadeddata"; break;
        case MF_MEDIA_ENGINE_EVENT_CANPLAY: name = "canplay"; break;
        case MF_MEDIA_ENGINE_EVENT_PLAY: name = "play"; break;
        case MF_MEDIA_ENGINE_EVENT_PLAYING: name = "playing"; break;
        case MF_MEDIA_ENGINE_EVENT_WAITING: name = "waiting"; break;
        case MF_MEDIA_ENGINE_EVENT_PAUSE: name = "pause"; break;
        case MF_MEDIA_ENGINE_EVENT_ENDED: name = "ended"; break;
        case MF_MEDIA_ENGINE_EVENT_ERROR: name = "error"; break;
        case MF_MEDIA_ENGINE_EVENT_TIMEUPDATE: return S_OK;
        default: break;
        }
        std::printf("mf event: %s (%lu) param1=%p\n", name, event, reinterpret_cast<void *>(param1));
        return S_OK;
    }
};

int probe_wic_selftest()
{
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::printf("CoInitializeEx -> 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr))
        return 1;

    int failures = 0;
    {
        Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
        const HRESULT factory_hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                                    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        std::printf("WIC factory -> 0x%08lX\n", static_cast<unsigned long>(factory_hr));
        if (FAILED(factory_hr))
            return 1;

        const GUID formats[] = {GUID_WICPixelFormat32bppPBGRA, GUID_WICPixelFormat32bppRGBA};
        const WICBitmapCreateCacheOption options[] = {WICBitmapCacheOnDemand,
                                                      WICBitmapCacheOnLoad};
        for (const GUID &format : formats) {
            for (const WICBitmapCreateCacheOption option : options) {
                Microsoft::WRL::ComPtr<IWICBitmap> bitmap;
                const HRESULT created =
                    wic->CreateBitmap(1920, 1080, format, option, &bitmap);
                std::printf("CreateBitmap fmt=%08lX opt=%d -> 0x%08lX\n",
                            static_cast<unsigned long>(format.Data1),
                            static_cast<int>(option), static_cast<unsigned long>(created));
                if (FAILED(created))
                    ++failures;
            }
        }
    }
    CoUninitialize();
    std::printf("wic-selftest: %s\n", failures == 0 ? "passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_video_mf(const std::string &video_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto manifest = probe_video_manifests(tokens, video_id);
    if (!manifest || manifest->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }
    if (!manifest->drm_system.empty()) {
        std::printf("drm=%s present; spike only covers clear content\n",
                    manifest->drm_system.c_str());
        return 1;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool com_opened = SUCCEEDED(hr);
    if (FAILED(hr)) {
        std::printf("CoInitializeEx failed 0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }
    hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        std::printf("MFStartup failed 0x%08lX\n", static_cast<unsigned long>(hr));
        CoUninitialize();
        return 1;
    }

    int verdict = 1;
    {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL feature_level{};
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                           D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           nullptr, 0, D3D11_SDK_VERSION, &device, &feature_level, &context);
    std::printf("D3D11CreateDevice -> 0x%08lX (fl=0x%lx)\n", static_cast<unsigned long>(hr),
                static_cast<unsigned long>(feature_level));
    if (FAILED(hr))
        return 1;

    Microsoft::WRL::ComPtr<ID3D11Multithread> multithread;
    if (SUCCEEDED(context.As(&multithread)))
        multithread->SetMultithreadProtected(TRUE);

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> device_manager;
    UINT reset_token = 0;
    hr = MFCreateDXGIDeviceManager(&reset_token, &device_manager);
    if (SUCCEEDED(hr))
        hr = device_manager->ResetDevice(device.Get(), reset_token);
    std::printf("MFCreateDXGIDeviceManager -> 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr))
        return 1;

    Microsoft::WRL::ComPtr<IMFAttributes> attributes;
    MFCreateAttributes(&attributes, 4);
    ProbeEngineNotify *notify_raw = new ProbeEngineNotify();
    Microsoft::WRL::ComPtr<IMFMediaEngineNotify> notify(notify_raw);
    attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, device_manager.Get());
    attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get());
    attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);

    Microsoft::WRL::ComPtr<IMFMediaEngineClassFactory> factory;
    hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&factory));
    std::printf("CoCreateInstance(MFMediaEngineClassFactory) -> 0x%08lX\n",
                static_cast<unsigned long>(hr));
    if (FAILED(hr))
        return 1;

    Microsoft::WRL::ComPtr<IMFMediaEngine> engine;
    hr = factory->CreateInstance(0, attributes.Get(), &engine);
    std::printf("CreateInstance -> 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr))
        return 1;

    const std::wstring url(manifest->link.begin(), manifest->link.end());
    const BSTR source = SysAllocString(url.c_str());
    hr = engine->SetSource(source);
    SysFreeString(source);
    std::printf("SetSource -> 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr))
        return 1;
    hr = engine->Play();
    std::printf("Play -> 0x%08lX\n", static_cast<unsigned long>(hr));

    double duration = 0;
    unsigned long last_ready = 0;
    std::size_t frames = 0;
    std::uint64_t last_hash = 0;
    bool seeked = false;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    DWORD frame_width = 0;
    DWORD frame_height = 0;
    for (int tick_index = 0; tick_index < 40; ++tick_index) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const unsigned long ready = engine->GetReadyState();
        const double position = engine->GetCurrentTime();
        if (ready != last_ready) {
            std::printf("ready state %lu -> %lu at %.2fs\n", last_ready, ready, position);
            last_ready = ready;
        }
        if (duration == 0)
            duration = engine->GetDuration();
        if (ready < 3)
            continue;
        if (!seeked && duration > 0) {
            engine->SetCurrentTime(duration * 0.25);
            seeked = true;
            std::printf("seeked to %.2fs\n", duration * 0.25);
            continue;
        }

        DWORD width = 0;
        DWORD height = 0;
        engine->GetNativeVideoSize(&width, &height);
        if (width == 0 || height == 0)
            continue;

        if (!target) {
            std::printf("video source size %lux%lu\n", static_cast<unsigned long>(width),
                        static_cast<unsigned long>(height));
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            hr = device->CreateTexture2D(&desc, nullptr, &target);
            if (FAILED(hr)) {
                std::printf("CreateTexture2D target failed 0x%08lX\n",
                            static_cast<unsigned long>(hr));
                return 1;
            }
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            hr = device->CreateTexture2D(&desc, nullptr, &staging);
            if (FAILED(hr)) {
                std::printf("CreateTexture2D staging failed 0x%08lX\n",
                            static_cast<unsigned long>(hr));
                return 1;
            }
            frame_width = width;
            frame_height = height;
        }

        LONGLONG pts = 0;
        if (engine->OnVideoStreamTick(&pts) != S_OK)
            continue;
        const RECT dst{0, 0, static_cast<LONG>(frame_width), static_cast<LONG>(frame_height)};
        const MFARGB border{0, 0, 0, 255};
        hr = engine->TransferVideoFrame(target.Get(), nullptr, &dst, &border);
        if (FAILED(hr)) {
            std::printf("TransferVideoFrame failed 0x%08lX\n", static_cast<unsigned long>(hr));
            return 1;
        }

        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr)) {
            std::printf("Map failed 0x%08lX\n", static_cast<unsigned long>(hr));
            return 1;
        }
        std::uint64_t hash = 1469598103934665603ULL;
        const auto *row = static_cast<const unsigned char *>(mapped.pData);
        for (UINT y = 0; y < frame_height; ++y) {
            const auto *line = row + static_cast<std::size_t>(y) * mapped.RowPitch;
            for (UINT x = 0; x < frame_width * 4; ++x) {
                hash ^= line[x];
                hash *= 1099511628211ULL;
            }
        }
        context->Unmap(staging.Get(), 0);
        ++frames;
        std::printf("frame %zu pos=%.2fs hash=%llu %s\n", frames, position,
                    static_cast<unsigned long long>(hash),
                    frames == 1 || hash != last_hash ? "CHANGED" : "same");
        last_hash = hash;
        if (frames >= 5 || engine->GetCurrentTime() >= duration)
            break;
    }

    std::printf("spike verdict: duration=%.2fs frames=%zu state=%d %s\n", duration, frames,
                static_cast<int>(engine->GetReadyState()),
                frames >= 3 ? "GO - MediaEngine path viable" : "NO-GO - fallback to hand-rolled");
    verdict = frames >= 3 ? 0 : 1;
    }

    MFShutdown();
    if (com_opened)
        CoUninitialize();
    return verdict;
}

int probe_video_engine(const std::string &video_id, std::uint32_t display_width,
                       std::uint32_t display_height)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto manifest = probe_video_manifests(tokens, video_id);
    if (!manifest || manifest->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }
    if (!manifest->drm_system.empty()) {
        std::printf("drm=%s present; engine probe only covers clear content\n",
                    manifest->drm_system.c_str());
        return 1;
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool com_opened = SUCCEEDED(com);
    if (FAILED(com)) {
        std::printf("CoInitializeEx failed 0x%08lX\n", static_cast<unsigned long>(com));
        return 1;
    }

    std::size_t frames = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    double total_ms = 0;
    bool load_failed = false;
    {
        slidal::video::VideoEngine engine;
        if (!engine.load(manifest->link)) {
            std::printf("engine load failed: %s\n", engine.error().c_str());
            load_failed = true;
        } else {
            for (int tick = 0; tick < 120; ++tick) {
                std::this_thread::sleep_for(std::chrono::milliseconds(33));
                const auto start = std::chrono::steady_clock::now();
                auto frame = engine.render_frame(display_width, display_height);
                const auto end = std::chrono::steady_clock::now();
                total_ms += std::chrono::duration<double, std::milli>(end - start).count();
                if (frame) {
                    ++frames;
                    width = frame->width;
                    height = frame->height;
                }
            }
        }
    }

    if (com_opened)
        CoUninitialize();

    if (load_failed)
        return 1;

    std::printf("video-engine: frames=%zu avg=%.3f ms display=%ux%u last=%ux%u\n", frames,
                total_ms / 120.0, static_cast<unsigned>(display_width),
                static_cast<unsigned>(display_height), static_cast<unsigned>(width),
                static_cast<unsigned>(height));
    return frames >= 30 ? 0 : 1;
}

int probe_video_stall(const std::string &video_id, std::uint32_t display_width,
                      std::uint32_t display_height)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto manifest = probe_video_manifests(tokens, video_id);
    if (!manifest || manifest->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }
    if (!manifest->drm_system.empty()) {
        std::printf("drm=%s present; stall probe only covers clear content\n",
                    manifest->drm_system.c_str());
        return 1;
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool com_opened = SUCCEEDED(com);
    if (FAILED(com)) {
        std::printf("CoInitializeEx failed 0x%08lX\n", static_cast<unsigned long>(com));
        return 1;
    }

    int verdict = 0;
    {
        slidal::video::VideoEngine engine;
        if (!engine.load(manifest->link)) {
            std::printf("engine load failed: %s\n", engine.error().c_str());
            if (com_opened)
                CoUninitialize();
            return 1;
        }

        auto poll = [&](int ms, int phase, int count)
        {
            const auto start = std::chrono::steady_clock::now();
            int frames = 0;
            double max_call_ms = 0;
            for (int tick = 0; tick < count; ++tick) {
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                const auto t0 = std::chrono::steady_clock::now();
                auto frame = engine.render_frame(display_width, display_height);
                const auto t1 = std::chrono::steady_clock::now();
                const double call_ms =
                    std::chrono::duration<double, std::milli>(t1 - t0).count();
                max_call_ms = std::max(max_call_ms, call_ms);
                if (frame && frame->rgba_size > 0) {
                    ++frames;
                    const auto since_start =
                        std::chrono::duration<double, std::milli>(t1 - start).count();
                    std::printf("phase=%d t=%7.1fms call=%6.2fms frame=%ux%u pos=%llums\n",
                                phase, since_start, call_ms, frame->width, frame->height,
                                engine.position_ms());
                }
            }
            std::printf("phase=%d done: frames=%d/%d max_call=%.2fms pos=%llums\n\n",
                        phase, frames, count, max_call_ms, engine.position_ms());
        };

        std::printf("== phase 1: steady 33ms polling ==\n");
        poll(33, 1, 90);

        std::printf("== phase 2: freeze 4s (modal drag simulation, no polls) ==\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(4000));

        std::printf("== phase 3: resume 33ms polling ==\n");
        poll(33, 3, 240);

        std::printf("== phase 4: freeze again 3s ==\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(3000));

        std::printf("== phase 5: 1Hz slow consumer (drag with sluggish dispatch) ==\n");
        poll(1000, 5, 5);

        std::printf("== phase 6: resume 33ms polling ==\n");
        poll(33, 6, 240);
    }

    if (com_opened)
        CoUninitialize();
    return verdict;
}

int probe_dynamic_pages_raw(const std::string &page_type, const std::string &subject_id,
                            const std::string &include, const std::string &refresh_seed)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    std::vector<std::pair<std::string, std::string>> params = {
        {"deviceType", "DESKTOP"},
        {"systemType", "DESKTOP"},
        {"clientVersion", std::string{config::client_version}},
        {"filter[pageType]", page_type},
        {"locale", "en-US"},
        {"include", include}};
    if (!subject_id.empty()) {
        const std::string subject = subject_id.find(':') == std::string::npos
            ? "users:" + subject_id : subject_id;
        params.emplace_back("filter[subject]", subject);
    }
    if (!refresh_seed.empty())
        params.emplace_back("refreshSeed", refresh_seed);

    const std::string body = fetch(tokens, routes::dynamic_pages(), params);
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_dynamic_module_raw(const std::string &module_id, const std::string &include)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(
        tokens, Route{routes::openapi_base, "dynamicModules/" + module_id, routes::jsonapi_accept, true},
        {{"deviceType", "DESKTOP"},
         {"systemType", "DESKTOP"},
         {"clientVersion", std::string{config::client_version}},
         {"locale", "en-US"},
         {"include", include.empty() ? std::string{"items"} : include}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_dynamic_module_items_raw(const std::string &module_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(
        tokens,
        Route{routes::openapi_base, "dynamicModules/" + module_id + "/relationships/items",
              routes::jsonapi_accept, true},
        {{"deviceType", "DESKTOP"},
         {"systemType", "DESKTOP"},
         {"clientVersion", std::string{config::client_version}},
         {"locale", "en-US"},
         {"include", "items.coverArt,items.artists,items.albums,items.albums.coverArt"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_dynamic_page_parse(const std::string &page_type, const std::string &subject_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    std::vector<std::pair<std::string, std::string>> params = {
        {"deviceType", "DESKTOP"},
        {"systemType", "DESKTOP"},
        {"clientVersion", std::string{config::client_version}},
        {"filter[pageType]", page_type},
        {"locale", "en-US"},
        {"include",
         "modules.items,modules.items.coverArt,modules.items.artists,"
         "modules.items.albums,modules.items.albums.coverArt,modules.items.profileArt"}};
    if (!subject_id.empty()) {
        const std::string subject = subject_id.find(':') == std::string::npos
            ? "users:" + subject_id : subject_id;
        params.emplace_back("filter[subject]", subject);
    }

    const std::string body = fetch(tokens, routes::dynamic_pages(), params);
    if (body.empty())
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    const auto page = parse_dynamic_page(root);
    if (!page) {
        std::printf("parse_dynamic_page returned nothing\n");
        return 1;
    }

    std::printf("page id=%s type=%s modules=%zu next='%s'\n", page->id.c_str(),
                page->page_type.c_str(), page->modules.size(), page->next_cursor.c_str());

    for (const auto &module : page->modules) {
        std::size_t cards = 0;
        std::size_t tracks = 0;
        for (const auto &item : module.items) {
            if (item.is_track)
                ++tracks;
            else
                ++cards;
        }
        std::printf("  module '%s' layout=%d items=%zu (cards=%zu tracks=%zu)\n",
                    module.title.c_str(), static_cast<int>(module.layout), module.items.size(),
                    cards, tracks);

        for (const auto &item : module.items) {
            if (item.is_track) {
                std::printf("      track  %-38s album='%s' cover='%s' artists=%zu dur=%d\n",
                            item.track.title.c_str(), item.track.album.c_str(),
                            cover_url(item.track.cover, k_probe_row_size).c_str(),
                            item.track.artists.size(), item.track.duration);
                continue;
            }
            std::printf("      card   kind=%d %-34s sub='%s' cover='%s'\n", item.card.kind,
                        item.card.title.c_str(), item.card.subtitle.c_str(),
                        cover_url(item.card.cover, k_probe_row_size).c_str());
        }
    }

    return 0;
}

int probe_dynamic_pages_timing()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::vector<std::vector<std::pair<std::string, std::string>>> variants = {
        {{"include",
          "modules.items,modules.items.coverArt,modules.items.artists,modules.items.albums,"
          "modules.items.albums.coverArt,modules.items.profileArt"}},
        {{"include",
          "modules.items,modules.items.coverArt,modules.items.artists,modules.items.albums,"
          "modules.items.albums.coverArt,modules.items.profileArt"},
         {"fields[albums]", "title"}},
        {{"include",
          "modules.items,modules.items.coverArt,modules.items.artists,modules.items.albums,"
          "modules.items.albums.coverArt,modules.items.profileArt"},
         {"fields[albums]", "title"},
         {"fields[artworks]", "files"}},
        {{"include",
          "modules.items,modules.items.coverArt,modules.items.artists,modules.items.profileArt"}},
    };

    cpr::Session session;

    for (const auto &variant : variants) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            std::vector<std::pair<std::string, std::string>> params = {
                {"deviceType", "DESKTOP"},
                {"systemType", "DESKTOP"},
                {"clientVersion", std::string{config::client_version}},
                {"filter[pageType]", "HOME_FREE"},
                {"locale", "en-US"}};
            params.insert(params.end(), variant.begin(), variant.end());
            const std::string label = variant.front().second;

            cpr::Parameters p;
            for (const auto &[key, value] : params)
                p.Add({key, value});

            session.SetUrl(cpr::Url{std::string{routes::openapi_base} + "dynamicPages"});
            session.SetHeader(cpr::Header{{"User-Agent", "slidal-probe/1.0"},
                                          {"Accept", std::string{routes::jsonapi_accept}},
                                          {"Authorization", "Bearer " + tokens.access_token()}});
            session.SetParameters(p);

            const auto t0 = std::chrono::steady_clock::now();
            const cpr::Response response = session.Get();
            const auto t1 = std::chrono::steady_clock::now();
            std::printf("%5lldms  status=%ld bytes=%zu  params=%.45s\n",
                        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count(),
                        response.status_code, response.text.size(), label.c_str());
        }
    }
    return 0;
}

int probe_dynamic_feed_check(const std::string &page_type, const std::string &subject_id,
                             int runs, bool force_fallback)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    simdjson::dom::parser parser;

    const auto page_params = [&](std::vector<std::pair<std::string, std::string>> &params)
    {
        params.push_back({"deviceType", "DESKTOP"});
        params.push_back({"systemType", "DESKTOP"});
        params.push_back({"clientVersion", std::string{config::client_version}});
        params.push_back({"locale", "en-US"});
        params.push_back({"filter[pageType]", page_type});
        params.push_back({"include", force_fallback
                                           ? "modules"
                                           : "modules.items,modules.items.coverArt,"
                                             "modules.items.artists,modules.items.albums,"
                                             "modules.items.albums.coverArt,"
                                             "modules.items.profileArt"});
        if (!subject_id.empty()) {
            const std::string subject = subject_id.find(':') == std::string::npos
                ? "users:" + subject_id : subject_id;
            params.push_back({"filter[subject]", subject});
        }
    };

    for (int run = 0; run < runs; ++run) {
        std::vector<std::pair<std::string, std::string>> params;
        page_params(params);

        const std::string body = fetch(tokens, routes::dynamic_pages(), params);
        if (body.empty())
            return 1;

        simdjson::dom::element root;
        if (parser.parse(body).get(root) != simdjson::SUCCESS) {
            std::printf("run %d: parse failed\n", run);
            continue;
        }

        auto page = parse_dynamic_page(root);
        if (!page) {
            std::printf("run %d: no page\n", run);
            continue;
        }

        std::size_t inlined = 0;
        std::size_t fallback = 0;
        std::size_t rendered = 0;

        for (auto &module : page->modules) {
            const bool wanted = module.layout == DynamicLayout::grid
                || module.layout == DynamicLayout::list;
            if (!wanted)
                continue;

            if (!module.items.empty()) {
                ++inlined;
                ++rendered;
                continue;
            }

            std::vector<std::pair<std::string, std::string>> module_params = {
                {"deviceType", "DESKTOP"},
                {"systemType", "DESKTOP"},
                {"clientVersion", std::string{config::client_version}},
                {"locale", "en-US"},
                {"include", "items.coverArt,items.artists,items.albums,"
                            "items.albums.coverArt,items.profileArt"}};

            const std::string module_body =
                fetch(tokens, routes::dynamic_module(module.id), module_params);
            if (module_body.empty())
                continue;

            simdjson::dom::element module_root;
            if (parser.parse(module_body).get(module_root) != simdjson::SUCCESS)
                continue;

            if (const auto fetched = parse_dynamic_module(module_root)) {
                module.items = fetched->items;
                if (!module.items.empty()) {
                    ++fallback;
                    ++rendered;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
        }

        std::printf("run %d: modules=%zu rendered=%zu (inlined=%zu fallback=%zu)\n", run,
                    page->modules.size(), rendered, inlined, fallback);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
    }

    return 0;
}

int probe_dynamic_cover_check(const std::string &page_type, const std::string &subject_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    std::vector<std::pair<std::string, std::string>> params = {
        {"deviceType", "DESKTOP"},
        {"systemType", "DESKTOP"},
        {"clientVersion", std::string{config::client_version}},
        {"locale", "en-US"},
        {"filter[pageType]", page_type},
        {"include",
         "modules.items,modules.items.coverArt,modules.items.artists,"
         "modules.items.albums,modules.items.albums.coverArt,modules.items.profileArt"}};
    if (!subject_id.empty()) {
        const std::string subject = subject_id.find(':') == std::string::npos
            ? "users:" + subject_id : subject_id;
        params.emplace_back("filter[subject]", subject);
    }

    const std::string body = fetch(tokens, routes::dynamic_pages(), params);
    if (body.empty())
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    const auto page = parse_dynamic_page(root);
    if (!page)
        return 1;

    int failures = 0;
    for (const auto &module : page->modules) {
        for (const auto &item : module.items) {
            if (item.is_track || item.card.cover.empty())
                continue;

            for (const int size : {k_probe_row_size, 640}) {
                const std::string url = cover_url(item.card.cover, size);
                const auto response   = cpr::Get(cpr::Url{url}, cpr::Timeout{15000});
                const bool ok         = response.status_code == 200 && !response.text.empty();
                if (!ok)
                    ++failures;

                std::printf("%-28s kind=%d %4dpx %-34s -> %ld %s\n", module.title.c_str(),
                            item.card.kind, size, item.card.title.c_str(), response.status_code,
                            ok ? "ok" : "FAIL");
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
            }
        }
    }

    std::printf("failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}

int probe_url_selftest()
{
    int failures = 0;
    const auto check = [&](bool condition, const char *label) {
        if (!condition) {
            std::printf("FAIL: %s\n", label);
            ++failures;
        }
    };

    check(resolve_media_url("", "https://lf.audio.tidal.com/seg/track.m4a")
              == "https://lf.audio.tidal.com/seg/track.m4a",
          "resolve_media_url absolute https tidal");

    check(resolve_media_url("https://base.audio.tidal.com/v1/", "seg/track.m4a")
              == "https://base.audio.tidal.com/v1/seg/track.m4a",
          "resolve_media_url relative resolution");

    check(!resolve_media_url("", "http://lf.audio.tidal.com/seg.m4a"),
          "resolve_media_url rejects http scheme");

    check(!resolve_media_url("", "https://evil.com/seg.m4a"),
          "resolve_media_url rejects non-tidal host");

    check(!resolve_media_url("", "https://evil-tidal.com/seg.m4a"),
          "resolve_media_url rejects suffix attack");

    check(!resolve_media_url("", "not-a-url"),
          "resolve_media_url rejects garbage");

    check(!resolve_media_url("", "//evil.com/path"),
          "resolve_media_url rejects protocol-relative without base");

    check(!resolve_media_url("https://base.audio.tidal.com/v1/", "//evil.com/path"),
          "resolve_media_url rejects //evil.host resolved against base");

    check(resolve_media_url("https://base.audio.tidal.com/v1/dir/", "../../seg.m4a")
              == "https://base.audio.tidal.com/seg.m4a",
          "resolve_media_url normalizes ../../ traversal");

    check(resolve_media_url("https://base.audio.tidal.com/v1/dir/", "/other/seg.m4a")
              == "https://base.audio.tidal.com/other/seg.m4a",
          "resolve_media_url absolute-path replacement");

    check(resolve_media_url("", "https://sp-ad-fa.audio.tidal.com/track/0.mp4?token=abc")
              == "https://sp-ad-fa.audio.tidal.com/track/0.mp4?token=abc",
          "resolve_media_url no-BaseURL absolute media URL");

    check(resolve_media_url("", "HTTPS://lf.audio.tidal.com/seg.m4a")
              == "https://lf.audio.tidal.com/seg.m4a",
          "resolve_media_url accepts uppercase HTTPS scheme");

    check(resolve_media_url("", "https://lgf.audio.tidal.com/mediatracks/CAE/0.flac?token=x==")
              == "https://lgf.audio.tidal.com/mediatracks/CAE/0.flac?token=x==",
          "resolve_media_url BTS-style URL with = padding");

    {
        const std::string url = "https://lf.audio.tidal.com/p/$Number$/seg?a=b+c/d=e";
        auto resolved = resolve_media_url("", url);
        check(resolved.has_value(), "resolve_media_url token chars parse");
        check(resolved.value() == url, "resolve_media_url token chars preserved");
    }

    {
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        const std::string json_str = R"({"links":{"next":"https://openapi.tidal.com/v2/x?page[cursor]=ABC123"}})";
        if (parser.parse(json_str).get(root) == simdjson::SUCCESS)
            check(next_page_cursor(root) == "ABC123", "next_page_cursor absolute URL");
        else
            check(false, "next_page_cursor absolute URL parse");
    }

    {
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        const std::string json_str = R"({"links":{"next":"/userCollectionTracks/me/relationships/items?include=items&limit=1&page%5Bcursor%5D=20"}})";
        if (parser.parse(json_str).get(root) == simdjson::SUCCESS)
            check(next_page_cursor(root) == "20", "next_page_cursor relative URL with percent-encoded key");
        else
            check(false, "next_page_cursor relative URL parse");
    }

    {
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        const std::string json_str = R"({"links":{"next":"/x?page%5Bcursor%5D=20#frag"}})";
        if (parser.parse(json_str).get(root) == simdjson::SUCCESS)
            check(next_page_cursor(root) == "20", "next_page_cursor strips fragment from query");
        else
            check(false, "next_page_cursor fragment test parse");
    }

    {
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        const std::string json_str = R"({"links":{"next":"https://openapi.tidal.com/v2/x"}})";
        if (parser.parse(json_str).get(root) == simdjson::SUCCESS)
            check(next_page_cursor(root).empty(), "next_page_cursor empty without cursor");
        else
            check(false, "next_page_cursor no-cursor parse");
    }

    const auto variant = [](const char *href, int width) { return ArtworkFile{href, width}; };

    check(cover_url({variant("https://resources.tidal.com/images/a/b/160x160.jpg", 160),
                     variant("https://resources.tidal.com/images/a/b/320x320.jpg", 320)}, 80)
              == "https://resources.tidal.com/images/a/b/160x160.jpg",
          "cover_url picks the smallest variant covering the request");

    check(cover_url({variant("https://resources.tidal.com/images/a/b/160x160.jpg", 160),
                     variant("https://resources.tidal.com/images/a/b/320x320.jpg", 320)}, 320)
              == "https://resources.tidal.com/images/a/b/320x320.jpg",
          "cover_url picks the exact variant when present");

    check(cover_url({variant("https://resources.tidal.com/images/a/b/160x160.jpg", 160)}, 640)
              == "https://resources.tidal.com/images/a/b/160x160.jpg",
          "cover_url falls back to the largest variant");

    check(cover_url({variant("https://evil.com/x.jpg", 80),
                     variant("https://resources.tidal.com/images/a/b/160x160.jpg", 160)}, 80)
              == "https://resources.tidal.com/images/a/b/160x160.jpg",
          "cover_url skips untrusted variants");

    check(cover_url({variant("http://resources.tidal.com/images/a/b/80x80.jpg", 80),
                     variant("https://evil.com/x.jpg", 160)}, 80).empty(),
          "cover_url rejects non-tidal variants");

    check(cover_url({}, 160).empty(), "cover_url empty without variants");

    check(cover_url({variant("https://resources.tidal.com/images/a/b/320x320.jpg", 0)}, 160)
              == "https://resources.tidal.com/images/a/b/320x320.jpg",
          "cover_url tolerates missing width metadata");

    check(slidal::url_extension("https://resources.tidal.com/images/abc/def/320x320.jpg") == ".jpg",
          "url_extension extracts extension from pathname");

    check(slidal::url_extension("https://resources.tidal.com/images/abc/def/320x320.jpg?token=abc&sig=x") == ".jpg",
          "url_extension ignores query string");

    check(slidal::url_extension("https://resources.tidal.com/images/abc/def/320x320.jpg#fragment") == ".jpg",
          "url_extension ignores fragment");

    check(slidal::url_extension("https://resources.tidal.com/images/abc/def/cover") == ".jpg",
          "url_extension falls back to .jpg when no extension");

    {
        auto redirect = ada::parse<ada::url_aggregator>("tidal://login/auth");
        auto lookalike = ada::parse<ada::url_aggregator>("tidal://login/auth.evil");
        check(redirect.has_value() && lookalike.has_value(), "OAuth lookalike URLs parse");
        check(!same_origin_path(*redirect, *lookalike), "same_origin_path rejects tidal://login/auth.evil");

        auto exact = ada::parse<ada::url_aggregator>("tidal://login/auth");
        check(exact.has_value() && same_origin_path(*redirect, *exact), "same_origin_path accepts exact match");
    }

    std::printf("url-selftest: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_hls_selftest()
{
    int failures = 0;
    const auto check = [&](bool condition, const char *name) {
        if (!condition) {
            std::printf("FAIL: %s\n", name);
            ++failures;
        }
    };
    const auto picked_is = [](const std::string &playlist, std::string_view expected) {
        const auto picked = pick_hls_variant(playlist);
        return picked && *picked == std::string{expected};
    };

    const std::string master =
        "#EXTM3U\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=450000,RESOLUTION=320x180\r\n"
        "low.m3u8\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=720000,RESOLUTION=640x360\r\n"
        "mid.m3u8\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=3100000,RESOLUTION=1280x720\r\n"
        "high.m3u8\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=6400000,AVERAGE-BANDWIDTH=6400000,RESOLUTION=1920x1080\r\n"
        "max.m3u8\r\n";
    check(picked_is(master, "max.m3u8"), "picks max bandwidth");

    const std::string average_first =
        "#EXTM3U\n"
        "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=9000000,BANDWIDTH=450000\n"
        "low.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=1000000\n"
        "mid.m3u8\n";
    check(picked_is(average_first, "mid.m3u8"), "ignores AVERAGE-BANDWIDTH");

    const std::string resolution_ignored =
        "#EXTM3U\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=8000000,RESOLUTION=320x180\n"
        "low-res.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=6400000,RESOLUTION=1920x1080\n"
        "high-res.m3u8\n";
    check(picked_is(resolution_ignored, "low-res.m3u8"), "bandwidth wins over resolution");

    const std::string relative =
        "#EXTM3U\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=900000,RESOLUTION=640x360\n"
        "relative/path.m3u8\n";
    check(picked_is(relative, "relative/path.m3u8"), "keeps relative variant URI");

    check(!pick_hls_variant("#EXTM3U\n"), "no variants returns empty");
    check(!pick_hls_variant(std::string{}), "empty playlist returns empty");

    std::printf("hls-selftest: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_swizzle_selftest()
{
    int failures = 0;
    const auto check = [&](bool condition, const char *name) {
        if (!condition) {
            std::printf("FAIL: %s\n", name);
            ++failures;
        }
    };
    const auto packed = [](std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a) {
        return static_cast<std::uint32_t>(b) | (static_cast<std::uint32_t>(g) << 8)
               | (static_cast<std::uint32_t>(r) << 16)
               | (static_cast<std::uint32_t>(a) << 24);
    };

    check(slidal::video::bgra_to_rgba(packed(1, 2, 3, 4)) == packed(3, 2, 1, 4),
          "swaps red and blue");
    check(slidal::video::bgra_to_rgba(packed(0, 0, 0, 255)) == packed(0, 0, 0, 255),
          "keeps black");
    check(slidal::video::bgra_to_rgba(packed(255, 255, 255, 255))
              == packed(255, 255, 255, 255),
          "keeps white");
    check(slidal::video::bgra_to_rgba(packed(0, 0, 0, 0)) == 0, "keeps transparent black");

    const auto rows_match = [](std::uint32_t width, std::uint32_t height, bool ssse3) {
        std::vector<std::uint8_t> src(static_cast<std::size_t>(width) * height * 4);
        std::vector<std::uint8_t> dst(src.size(), 0);
        for (std::size_t index = 0; index < src.size(); ++index)
            src[index] = static_cast<std::uint8_t>((index * 37 + 11) & 0xFF);
        if (ssse3)
            slidal::video::swizzle_rows_ssse3(src.data(), width * 4, dst.data(), width, height);
        else
            slidal::video::swizzle_rows(src.data(), width * 4, dst.data(), width, height);
        for (std::size_t index = 0; index < src.size(); index += 4) {
            std::uint32_t expected = 0;
            std::uint32_t actual = 0;
            std::memcpy(&expected, src.data() + index, sizeof expected);
            std::memcpy(&actual, dst.data() + index, sizeof actual);
            if (actual != slidal::video::bgra_to_rgba(expected))
                return false;
        }
        return true;
    };

    const slidal::video::CpuFeatures features = slidal::video::cpu_features();
    check(rows_match(13, 3, false), "swizzles rows with scalar tail");
    check(rows_match(16, 2, false), "swizzles AVX2-width rows");
    check(rows_match(568, 2, false), "swizzles display-width rows");

    if (features.ssse3) {
        check(rows_match(13, 3, true), "swizzles SSSE3 rows with scalar tail");
        check(rows_match(16, 2, true), "swizzles SSSE3 rows");
        check(rows_match(568, 2, true), "swizzles SSSE3 display-width rows");
    }

    std::printf("swizzle-selftest: %s (ssse3=%d avx2=%d)\n",
                failures == 0 ? "all passed" : "FAILED", features.ssse3 ? 1 : 0,
                features.avx2 ? 1 : 0);
    return failures == 0 ? 0 : 1;
}

int probe_swizzle_bench()
{
    const auto measure = [](auto fn, const std::vector<std::uint8_t> &src, std::size_t pitch,
                            std::vector<std::uint8_t> &dst, std::uint32_t width,
                            std::uint32_t height) {
        fn(src.data(), pitch, dst.data(), width, height);
        const auto start = std::chrono::steady_clock::now();
        for (int iteration = 0; iteration < 50; ++iteration)
            fn(src.data(), pitch, dst.data(), width, height);
        const auto end = std::chrono::steady_clock::now();
        return std::chrono::duration<double, std::milli>(end - start).count() / 50.0;
    };

    const slidal::video::CpuFeatures features = slidal::video::cpu_features();
    for (const auto [width, height] : { std::pair{568u, 320u}, std::pair{1920u, 1080u} }) {
        const std::uint32_t tight = width * 4;
        const std::uint32_t pitch = (tight + 255) & ~255u;
        std::vector<std::uint8_t> src(static_cast<std::size_t>(pitch) * height);
        std::vector<std::uint8_t> dst(static_cast<std::size_t>(tight) * height);
        for (std::size_t index = 0; index < src.size(); ++index)
            src[index] = static_cast<std::uint8_t>(index * 31);

        std::printf("swizzle-bench %ux%u pitch=%u: scalar %.4f ms", width, height, pitch,
                    measure(slidal::video::swizzle_rows_scalar, src, pitch, dst, width, height));
        if (features.ssse3)
            std::printf(", ssse3 %.4f ms",
                        measure(slidal::video::swizzle_rows_ssse3, src, pitch, dst, width, height));
        if (features.avx2)
            std::printf(", avx2 %.4f ms",
                        measure(slidal::video::swizzle_rows_avx2, src, pitch, dst, width, height));
        std::printf("\n");

        volatile std::uint8_t sink = dst[0];
        (void)sink;
    }
    return 0;
}

int probe_output_size_selftest()
{
    int failures = 0;
    const auto check = [&](std::uint32_t source_width, std::uint32_t source_height,
                           std::uint32_t display_width, std::uint32_t display_height,
                           std::uint32_t expected_width, std::uint32_t expected_height,
                           const char *name) {
        const auto [width, height] = slidal::video::output_size(
            source_width, source_height, display_width, display_height);
        if (width != expected_width || height != expected_height) {
            std::printf("FAIL: %s expected %ux%u got %ux%u\n", name,
                        static_cast<unsigned>(expected_width),
                        static_cast<unsigned>(expected_height), static_cast<unsigned>(width),
                        static_cast<unsigned>(height));
            ++failures;
        }
    };

    check(1920, 1080, 1920, 1080, 1920, 1080, "native");
    check(1920, 1080, 3840, 2160, 1920, 1080, "never upscale");
    check(1920, 1080, 1280, 720, 1280, 720, "1.5x downscale");
    check(1920, 1080, 960, 540, 960, 540, "2x downscale");
    check(1920, 1080, 568, 320, 960, 540, "2x floor");
    check(1280, 720, 160, 90, 640, 360, "720p PiP floor");
    check(854, 480, 160, 90, 427, 240, "480p PiP floor");
    check(1920, 1080, 0, 0, 1920, 1080, "no display cap");

    std::printf("output-size-selftest: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_date_selftest()
{
    int failures = 0;
    const auto check = [&](std::string_view iso, std::int64_t expected) {
        const std::int64_t actual = iso_timestamp_seconds(iso);
        if (actual != expected) {
            std::printf("FAIL: %.*s expected %lld got %lld\n", static_cast<int>(iso.size()),
                        iso.data(), static_cast<long long>(expected),
                        static_cast<long long>(actual));
            ++failures;
        }
    };

    check("2026-10-02T16:24:21.973Z", 1790958261);
    check("2026-03-24T16:37:19.135006Z", 1774370239);
    check("2026-06-29T20:43:57Z", 1782765837);
    check("2020-01-01T00:00:00+02:00", 1577829600);
    check("2020-01-01T00:00:00-0500", 1577854800);
    check("2020-02-30T00:00:00Z", 0);
    check("2020-13-45T00:00:00Z", 0);
    check("", 0);

    std::printf("date-selftest: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_text_selftest()
{
    const slidal::TextCollator collator{"en-US"};
    int failures = 0;
    const auto check = [&](std::string_view lhs, std::string_view rhs, int expected_sign) {
        const int actual = collator.compare(lhs, rhs);
        const int sign   = actual == 0 ? 0 : (actual < 0 ? -1 : 1);
        if (sign != expected_sign) {
            std::printf("FAIL: compare(%.*s, %.*s) expected %d got %d\n",
                        static_cast<int>(lhs.size()), lhs.data(),
                        static_cast<int>(rhs.size()), rhs.data(), expected_sign, sign);
            ++failures;
        }
    };

    check("apple", "banana", -1);
    check("banana", "apple", 1);
    check("Banana", "banana", 0);
    check("ashley", "Ariana", 1);
    check("Edith", "Édith", -1);
    check("Zayn", "Øresund", 1);
    check("", "a", -1);
    check("a", "a", 0);

    std::printf("text-selftest: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int probe_pagination_check()
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::user_tracks(), {{"include", "items"}, {"limit", "1"}});
    if (body.empty()) {
        std::printf("fetch failed\n");
        return 1;
    }

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    const std::string cursor = next_page_cursor(root);
    std::printf("next_cursor='%s' (len=%zu)\n", cursor.c_str(), cursor.size());
    return cursor.empty() ? 1 : 0;
}

int probe_album_check(const std::string &album_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string detail_body =
        fetch(tokens, routes::album(album_id),
              {{"include", "items,items.artists,items.albums,artists,coverArt,providers"}});
    if (detail_body.empty())
        return 1;

    simdjson::dom::parser parser;
    simdjson::dom::element detail_root;
    if (parser.parse(detail_body).get(detail_root) != simdjson::SUCCESS) {
        std::printf("detail parse failed\n");
        return 1;
    }

    const auto detail = parse_album_detail(detail_root);
    if (!detail) {
        std::printf("detail model parse failed\n");
        return 1;
    }

    std::size_t total = detail->tracks.size();
    std::printf("numberOfItems=%d tracks=%zu next_cursor=%s\n", detail->album.number_of_items,
                total, detail->next_cursor.c_str());

    std::string cursor = detail->next_cursor;
    int pages          = 0;
    while (!cursor.empty() && pages < 20) {
        const std::string page_body =
            fetch(tokens, routes::album_items(album_id),
                  {{"include", "items,items.artists,items.albums,items.albums.coverArt"},
                   {"page[cursor]", cursor}});
        if (page_body.empty())
            break;

        simdjson::dom::element page_root;
        if (parser.parse(page_body).get(page_root) != simdjson::SUCCESS) {
            std::printf("page parse failed\n");
            break;
        }

        const auto page = parse_playlist_items(page_root);
        if (!page || page->tracks.empty())
            break;

        total += page->tracks.size();
        ++pages;
        const Track &first = page->tracks.front();
        const Track &last  = page->tracks.back();
        std::printf("page %d: %zu tracks (%s d%d t%d .. %s d%d t%d)\n", pages, page->tracks.size(),
                    first.title.c_str(), first.disc_number, first.track_number, last.title.c_str(),
                    last.disc_number, last.track_number);
        cursor = page->next_cursor;
    }

    std::printf("total tracks=%zu pages=%d\n", total, pages);
    return total == static_cast<std::size_t>(detail->album.number_of_items) ? 0 : 1;
}

int probe_pkce_selftest()
{
    const std::string challenge =
        generate_code_challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
    const bool challenge_ok =
        challenge == "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
    std::printf("code_challenge: %s\n", challenge.c_str());
    std::printf("expected:       E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM\n");
    std::printf("match: %s\n", challenge_ok ? "PASS" : "FAIL");

    const std::string verifier = generate_code_verifier();
    const bool verifier_ok = verifier.size() == 43;
    std::printf("code_verifier: %s (len=%zu)\n", verifier.c_str(), verifier.size());
    std::printf("len==43: %s\n", verifier_ok ? "PASS" : "FAIL");

    return (challenge_ok && verifier_ok) ? 0 : 1;
}

struct ProbeDashReader final : slidal::audio::Fmp4ByteReader {
    explicit ProbeDashReader(slidal::audio::DashStream &s) : stream(s) {}
    slidal::audio::DashStream &stream;
    std::size_t read_at(std::uint64_t offset, unsigned char *destination,
                        std::size_t bytes) override
    {
        return stream.read_at(offset, destination, bytes);
    }
};

int probe_demux_check(const std::string &track_id, const std::string &quality)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const Route route = routes::playback_info(track_id, quality);
    const std::string body = fetch(tokens, route,
                                   {{"audioquality", quality},
                                    {"playbackmode", "STREAM"},
                                    {"assetpresentation", "FULL"}});
    if (body.empty())
        return 1;

    const auto resolved = parse_playback_info(body);
    if (!resolved) {
        std::printf("parse failed\n");
        return 1;
    }
    if (!resolved->is_dash()) {
        std::printf("track is not DASH\n");
        return 1;
    }

    slidal::audio::DashStream stream(resolved->dash_segments);
    ProbeDashReader reader(stream);
    slidal::audio::Fmp4Demux demux;
    if (!demux.open(reader)) {
        std::printf("demux failed: %s\n", demux.error().c_str());
        return 1;
    }
    const slidal::audio::Fmp4TrackConfig &config = demux.config();
    const std::string asc_md5 =
        slidal::md5_hex({reinterpret_cast<const char *>(config.audio_specific_config.data()),
                 config.audio_specific_config.size()})
            .value_or("n/a");
    std::printf("config: rate=%d ch=%d timescale=%llu track=%llu asc_md5=%s\n",
                config.sample_rate, config.channels,
                static_cast<unsigned long long>(config.media_timescale),
                static_cast<unsigned long long>(config.track_id), asc_md5.c_str());

    std::vector<unsigned char> au_bytes;
    std::vector<slidal::audio::Fmp4AccessUnit> aus;
    std::vector<unsigned char> all_au_bytes;
    std::size_t total_aus = 0;
    std::size_t batch_count = 0;
    std::uint64_t first_dts = 0;
    std::uint64_t last_dts = 0;
    const std::size_t media_segments = stream.segment_count() - 1;
    for (std::size_t batch = 0; batch < media_segments; ++batch) {
        aus.clear();
        if (!demux.next_batch(aus)) {
            std::printf("demux batch %zu failed: %s\n", batch, demux.error().c_str());
            return 1;
        }
        ++batch_count;
        for (const slidal::audio::Fmp4AccessUnit &au : aus) {
            au_bytes.resize(au.size);
            std::size_t filled = 0;
            while (filled < au.size) {
                const std::size_t taken =
                    stream.read_at(au.offset + filled, au_bytes.data() + filled, au.size - filled);
                if (taken == 0) {
                    std::printf("stream ended reading access unit\n");
                    return 1;
                }
                filled += taken;
            }
            all_au_bytes.insert(all_au_bytes.end(), au_bytes.begin(), au_bytes.end());
            if (total_aus == 0)
                first_dts = au.decode_time;
            last_dts = au.decode_time;
            ++total_aus;
        }
    }
    const std::string au_md5 =
        slidal::md5_hex({reinterpret_cast<const char *>(all_au_bytes.data()), all_au_bytes.size()})
            .value_or("n/a");
    std::printf("total: batches=%zu aus=%zu bytes=%zu first_dts=%llu last_dts=%llu au_md5=%s\n",
                batch_count, total_aus, all_au_bytes.size(),
                static_cast<unsigned long long>(first_dts),
                static_cast<unsigned long long>(last_dts), au_md5.c_str());
    return 0;
}

int probe_video_codecs(const std::string &video_id)
{
    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const auto picked = probe_video_manifests(tokens, video_id);
    if (!picked || picked->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }

    const auto link_response = cpr::Get(cpr::Url{picked->link}, cpr::Timeout{30000});
    if (link_response.status_code != 200) {
        std::printf("manifest fetch -> HTTP %ld\n", link_response.status_code);
        return 1;
    }
    const std::string &body = link_response.text;

    if (body.find("#EXTM3U") != std::string::npos) {
        bool found = false;
        for (const auto &line : hls_lines(body)) {
            if (!line.starts_with("#EXT-X-STREAM-INF"))
                continue;
            const std::string codecs = quoted_attribute(line, "CODECS");
            if (!codecs.empty()) {
                std::printf("hls variant: %s\n", codecs.c_str());
                found = true;
            }
        }
        if (!found)
            std::printf("hls manifest carries no CODECS attributes\n");
        return 0;
    }

    std::set<std::string> codecs;
    for (std::size_t at = body.find("codecs=\""); at != std::string::npos;
         at = body.find("codecs=\"", at + 8)) {
        const std::size_t value = at + 8;
        const std::size_t end = body.find('"', value);
        if (end != std::string::npos)
            codecs.emplace(body.substr(value, end - value));
    }
    for (const auto &codec : codecs)
        std::printf("dash: %s\n", codec.c_str());
    if (codecs.empty())
        std::printf("dash manifest carries no codecs attributes\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && (std::string{argv[1]} == "selftest" || std::string{argv[1]} == "--selftest"))
        return probe_pkce_selftest();

    if (argc > 1 && std::string{argv[1]} == "url-selftest")
        return probe_url_selftest();

    if (argc > 1 && std::string{argv[1]} == "hls-selftest")
        return probe_hls_selftest();

    if (argc > 1 && std::string{argv[1]} == "swizzle-selftest")
        return probe_swizzle_selftest();

    if (argc > 1 && std::string{argv[1]} == "output-size-selftest")
        return probe_output_size_selftest();

    if (argc > 1 && std::string{argv[1]} == "swizzle-bench")
        return probe_swizzle_bench();

    if (argc > 1 && std::string{argv[1]} == "date-selftest")
        return probe_date_selftest();

    if (argc > 1 && std::string{argv[1]} == "text-selftest")
        return probe_text_selftest();

    if (argc > 1 && std::string{argv[1]} == "pagination-check")
        return probe_pagination_check();

    if (argc > 2 && std::string{argv[1]} == "album-check")
        return probe_album_check(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "playback-raw")
        return probe_playback_raw(argv[2], argc > 3 ? argv[3] : "HI_RES_LOSSLESS");

    if (argc > 2 && std::string{argv[1]} == "playback-parse")
        return probe_playback_parse(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "stream-check")
        return probe_stream_check(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "demux-check")
        return probe_demux_check(argv[2], argc > 3 ? argv[3] : "HIGH");

    if (argc > 2 && std::string{argv[1]} == "video-codecs")
        return probe_video_codecs(argv[2]);


    if (argc > 2 && std::string{argv[1]} == "lyrics-v2-raw")
        return probe_lyrics_v2_raw(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "lyrics-parse")
        return probe_lyrics_parse(argv[2]);

    if (argc > 1 && std::string{argv[1]} == "playlists")
        return probe_playlists();

    if (argc > 1 && std::string{argv[1]} == "collection-sort-check")
        return probe_collection_sort_check();

    if (argc > 1 && std::string{argv[1]} == "me-user-raw")
        return probe_me_user_raw();

    if (argc > 2 && std::string{argv[1]} == "playlist-raw")
        return probe_playlist_raw(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "folder-raw")
        return probe_folder_raw(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "v1-search-raw")
        return probe_v1_search_raw(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "search-timing")
        return probe_search_timing(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "search-history")
        return probe_search_history(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "search-history-flow")
        return probe_search_history_flow(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "raw-path")
        return probe_raw_path(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "v1-raw")
        return probe_v1_raw(argv[2], false);

    if (argc > 2 && std::string{argv[1]} == "v1-delete")
        return probe_v1_raw(argv[2], true);

    if (argc > 1 && std::string{argv[1]} == "collaboration-selftest")
        return probe_collaboration_selftest();

    if (argc > 2 && std::string{argv[1]} == "collaborators")
        return probe_collaborators(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "share-create")
        return probe_share_create(argv[2], argc > 3 ? std::atoi(argv[3]) : 7);

    if (argc > 2 && std::string{argv[1]} == "share-resolve")
        return probe_share_resolve(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "share-delete")
        return probe_share_delete(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "saved-share-create")
        return probe_saved_share_create(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "collaboration-check")
        return probe_collaboration_check(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "playlist-items-check")
        return probe_playlist_items_check(argv[2], argc > 3 ? argv[3] : "");

    if (argc > 2 && std::string{argv[1]} == "playlist-videos")
        return probe_playlist_videos(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "playlist-items-parse")
        return probe_playlist_items_parse(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "folder-create")
        return probe_folder_create(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "folder-delete")
        return probe_folder_delete(argv[2]);

    if (argc > 1 && std::string{argv[1]} == "folder-check")
        return probe_folder_check();

    if (argc > 3 && std::string{argv[1]} == "cover-upload")
        return probe_playlist_cover(argv[2], argv[3]);

    if (argc > 2 && std::string{argv[1]} == "playlist-create")
        return probe_playlist_create(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "playlist-delete")
        return probe_playlist_delete(argv[2]);

    if (argc > 3 && std::string{argv[1]} == "folder-add")
        return probe_folder_add(argv[2], argv[3]);

    if (argc > 3 && std::string{argv[1]} == "folder-remove")
        return probe_folder_remove(argv[2], argv[3]);

    if (argc > 1 && std::string{argv[1]} == "user-playlists-raw")
        return probe_user_playlists_raw();

    if (argc > 2 && std::string{argv[1]} == "artist-raw")
        return probe_artist_raw(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "video-poc")
        return probe_video_poc(argv[2]);

    if (argc > 3 && std::string{argv[1]} == "video-save")
        return probe_video_save(argv[2], argv[3]);

    if (argc > 1 && std::string{argv[1]} == "wic-selftest")
        return probe_wic_selftest();

    if (argc > 2 && std::string{argv[1]} == "video-mf")
        return probe_video_mf(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "video-engine") {
        const std::uint32_t width =
            argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[3])) : 568;
        const std::uint32_t height =
            argc > 4 ? static_cast<std::uint32_t>(std::atoi(argv[4])) : 320;
        return probe_video_engine(argv[2], width, height);
    }

    if (argc > 2 && std::string{argv[1]} == "video-stall") {
        const std::uint32_t width =
            argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[3])) : 568;
        const std::uint32_t height =
            argc > 4 ? static_cast<std::uint32_t>(std::atoi(argv[4])) : 320;
        return probe_video_stall(argv[2], width, height);
    }

    if (argc > 2 && std::string{argv[1]} == "video-desktop-raw")
    {
        TokenStore tokens;
        if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
            std::printf("no valid stored tokens\n");
            return 1;
        }
        const Route route{routes::desktop_base,
                          "videos/" + std::string{argv[2]} + "/playbackinfo", "*/*", true,
                          {{"x-tidal-token", std::string{config::client_id}},
                           {"x-tidal-streamingsessionid", generate_uuid()}}};
        cpr::Header headers{{"Accept", std::string{route.accept}},
                            {"User-Agent", std::string{config::user_agent}},
                            {"Authorization", "Bearer " + tokens.access_token()}};
        for (const auto &[key, value] : route.extra_headers)
            headers[key] = value;
        const auto response = cpr::Get(
            cpr::Url{std::string{route.base} + std::string{route.path}}, headers,
            cpr::Parameters{{"videoquality", "HIGH"},
                            {"playbackmode", "STREAM"},
                            {"assetpresentation", "FULL"}});
        std::printf("HTTP %ld\n%s\n", response.status_code, response.text.c_str());
        return 0;
    }

    if (argc > 2 && std::string{argv[1]} == "video-scan")
    {
        const int max_videos = std::atoi(argv[2]);
        std::vector<std::string> queries;
        for (int index = 3; index < argc; ++index)
            queries.emplace_back(argv[index]);
        return probe_video_scan(max_videos > 0 ? max_videos : 20, queries);
    }

    if (argc > 2 && std::string{argv[1]} == "dynamic-pages-raw")
        return probe_dynamic_pages_raw(argv[2], argc > 3 ? argv[3] : "",
                                      argc > 4 ? argv[4] : "modules",
                                      argc > 5 ? argv[5] : "");

    if (argc > 1 && std::string{argv[1]} == "dynamic-pages-timing")
        return probe_dynamic_pages_timing();

    if (argc > 2 && std::string{argv[1]} == "dynamic-page-parse")
        return probe_dynamic_page_parse(argv[2], argc > 3 ? argv[3] : "");

    if (argc > 2 && std::string{argv[1]} == "dynamic-cover-check")
        return probe_dynamic_cover_check(argv[2], argc > 3 ? argv[3] : "");

    if (argc > 2 && std::string{argv[1]} == "dynamic-feed-check")
        return probe_dynamic_feed_check(argv[2], argc > 3 ? argv[3] : "",
                                        argc > 4 ? std::atoi(argv[4]) : 5,
                                        argc > 5 && std::string{argv[5]} == "force");

    if (argc > 2 && std::string{argv[1]} == "dynamic-module-raw")
        return probe_dynamic_module_raw(argv[2], argc > 3 ? argv[3] : "");

    if (argc > 2 && std::string{argv[1]} == "dynamic-module-items-raw")
        return probe_dynamic_module_items_raw(argv[2]);

    const std::string album_id = argc > 1 ? argv[1] : "77640617";

    TokenStore tokens;
    if (tokens.load() != KeychainResult::loaded || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(
        tokens, routes::album(album_id),
        {{"include",
          "items,items.artists,items.albums,items.albums.coverArt,artists,coverArt,providers"}});

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS) {
        std::printf("parse failed\n");
        return 1;
    }

    std::printf("--- data[0] ---\n");
    simdjson::dom::element first;
    if (root["data"].at(0).get(first) == simdjson::SUCCESS) {
        std::printf("%s\n", simdjson::minify(first).c_str());
    }

    simdjson::dom::array included;
    if (root["included"].get_array().get(included) != simdjson::SUCCESS)
        return 0;

    std::printf("--- included types ---\n");
    std::string last;
    for (auto entry : included) {
        std::string type{std::string_view(entry["type"].get_string().value())};
        if (type != last) {
            std::printf("%s\n", type.c_str());
            last = type;
        }
    }

    std::printf("--- first albums resource ---\n");
    for (auto entry : included) {
        std::string type{std::string_view(entry["type"].get_string().value())};
        if (type == "albums") {
            std::printf("%s\n", simdjson::minify(entry).c_str());
            break;
        }
    }

    std::printf("--- first track resource ---\n");
    for (auto entry : included) {
        std::string type{std::string_view(entry["type"].get_string().value())};
        if (type == "tracks") {
            std::printf("%s\n", simdjson::minify(entry).c_str());
            break;
        }
    }

    if (const auto detail = parse_album_detail(root)) {
        for (std::size_t i = 0; i < detail->tracks.size() && i < 5; ++i)
            std::printf("track %-40s album_id=%d album='%s' cover='%s'\n",
                        detail->tracks[i].title.c_str(), detail->tracks[i].album_id,
                        detail->tracks[i].album.c_str(),
                        cover_url(detail->tracks[i].cover, k_probe_row_size).c_str());
    }

    return 0;
}
