#include "core/hash.h"
#include "core/tidal/auth.h"
#include "core/tidal/collaboration.h"
#include "core/tidal/models.h"
#include "core/tidal/playback.h"
#include "core/tidal/routes.h"
#include "core/tidal/token_store.h"
#include "core/tidal/url_policy.h"
#include "core/tidal/lyrics.h"
#include "core/image/image_store.h"
#include "core/text_collation.h"

#include <ada.h>
#include <cpr/cpr.h>
#include <pugixml.hpp>
#include <simdjson.h>

#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cstdlib>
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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

int probe_collection_sort_check()
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(tokens, routes::folder_items(folder_id),
                                   {{"include", "items.coverArt, items.owners, items.ownerProfiles"},
                                    {"sort", "-lastModifiedAt"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_raw_path(const std::string &path)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    return revoke_share(tokens, share_id) ? 0 : 1;
}

int probe_saved_share_create(const std::string &share_id)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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

int probe_playlist_raw(const std::string &playlist_id)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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

std::optional<VideoManifest> parse_video_manifest(const std::string &body)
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

int probe_video_poc(const std::string &video_id)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string video_body = fetch(tokens, routes::video(video_id), {});
    std::string title;
    if (!video_body.empty()) {
        simdjson::dom::parser parser;
        simdjson::dom::element root;
        if (parser.parse(video_body).get(root) == simdjson::SUCCESS)
            if (const auto data = json::field(root, "data"))
                if (const auto attributes = json::field(*data, "attributes"))
                    title = json::str(*attributes, "title");
    }
    std::printf("video %s title='%s'\n", video_id.c_str(), title.c_str());

    simdjson::dom::parser parser;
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
        const auto manifest = parse_video_manifest(body);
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

    const VideoManifest *manifest = download_manifest ? &*download_manifest
                                                      : playback_manifest ? &*playback_manifest
                                                                          : nullptr;
    if (!manifest || manifest->link.empty()) {
        std::printf("no usable manifest link\n");
        return 1;
    }

    const auto link_response = cpr::Get(cpr::Url{manifest->link}, cpr::Timeout{30000});
    std::printf("manifest fetch -> HTTP %ld type='%s' bytes=%zu\n", link_response.status_code,
                link_response.header["Content-Type"].c_str(), link_response.text.size());
    if (link_response.status_code != 200) {
        std::printf("%s\n", link_response.text.substr(0, 2000).c_str());
        return 1;
    }
    const std::string &mpd = link_response.text;

    pugi::xml_document document;
    const pugi::xml_parse_result parsed = document.load_buffer(mpd.data(), mpd.size());
    if (!parsed) {
        std::printf("manifest is not XML; first 1500 bytes:\n%s\n", mpd.substr(0, 1500).c_str());
        return 0;
    }

    std::set<std::string> protection_schemes;
    for (const pugi::xml_node node : document.select_nodes(
             "//*[local-name()='ContentProtection']")) {
        protection_schemes.emplace(node.node().attribute("schemeIdUri").as_string());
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
                representation.node().attribute("bandwidth").as_string(), initialization.c_str(),
                media.c_str());
    if (media.empty() || initialization.empty())
        return 0;

    const std::filesystem::path out_dir = "build/probe-video";
    std::filesystem::create_directories(out_dir);

    const auto init_url = resolve_media_url("", initialization);
    if (!init_url) {
        std::printf("init segment url rejected by url policy\n");
        return 1;
    }
    const auto init_path = out_dir / (video_id + "-init.m4s");
    if (const std::string error = download_segment(*init_url, init_path); !error.empty()) {
        std::printf("init download failed: %s\n", error.c_str());
        return 1;
    }
    std::ifstream init_file(init_path, std::ios::binary);
    const std::string init_bytes{std::istreambuf_iterator<char>{init_file},
                                 std::istreambuf_iterator<char>{}};
    std::set<std::string> init_types;
    collect_boxes(init_bytes, 6, init_types);
    std::printf("init boxes:");
    for (const auto &type : init_types)
        std::printf(" %s", type.c_str());
    std::printf("\n");

    std::string media_sample = media;
    const auto number_token = media_sample.find("$Number$");
    if (number_token != std::string::npos)
        media_sample.replace(number_token, 8, "1");
    const auto media_url = resolve_media_url("", media_sample);
    if (!media_url) {
        std::printf("media segment url rejected by url policy\n");
        return 1;
    }
    const auto media_path = out_dir / (video_id + "-seg1.m4s");
    if (const std::string error = download_segment(*media_url, media_path); !error.empty()) {
        std::printf("media download failed: %s\n", error.c_str());
        return 1;
    }
    std::ifstream media_file(media_path, std::ios::binary);
    const std::string media_bytes{std::istreambuf_iterator<char>{media_file},
                                  std::istreambuf_iterator<char>{}};
    std::set<std::string> media_types;
    collect_boxes(media_bytes, 6, media_types);
    std::printf("segment boxes:");
    for (const auto &type : media_types)
        std::printf(" %s", type.c_str());
    std::printf("\n");

    const bool encrypted_boxes =
        init_types.count("tenc") || init_types.count("encv") || media_types.count("tenc")
        || media_types.count("encv");
    const bool clear_video_codec =
        init_types.count("avc1") || init_types.count("hvc1") || init_types.count("av01")
        || init_types.count("dvh1");

    std::printf("verdict: drmData=%s mpd-ContentProtection=%zu schemes sample-encryption=%s "
                "clear-codec=%s -> %s\n",
                manifest->drm_system.empty() ? "absent" : manifest->drm_system.c_str(),
                protection_schemes.size(), encrypted_boxes ? "yes" : "no",
                clear_video_codec ? "yes" : "no",
                (manifest->drm_system.empty() && !encrypted_boxes && clear_video_codec)
                    ? "plain download works, no decryption needed"
                    : "decryption work required");
    return 0;
}

int probe_dynamic_pages_raw(const std::string &page_type, const std::string &subject_id,
                            const std::string &include, const std::string &refresh_seed)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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

int probe_dynamic_module_raw(const std::string &module_id)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
        std::printf("no valid stored tokens\n");
        return 1;
    }

    const std::string body = fetch(
        tokens, Route{routes::openapi_base, "dynamicModules/" + module_id, routes::jsonapi_accept, true},
        {{"deviceType", "DESKTOP"},
         {"systemType", "DESKTOP"},
         {"clientVersion", std::string{config::client_version}},
         {"locale", "en-US"},
         {"include", "items"}});
    std::printf("%s\n", body.c_str());
    return 0;
}

int probe_dynamic_module_items_raw(const std::string &module_id)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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

int probe_dynamic_feed_check(const std::string &page_type, const std::string &subject_id,
                             int runs, bool force_fallback)
{
    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
    if (!tokens.load() || !tokens.ensure_fresh()) {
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

int main(int argc, char **argv)
{
    if (argc > 1 && (std::string{argv[1]} == "selftest" || std::string{argv[1]} == "--selftest"))
        return probe_pkce_selftest();

    if (argc > 1 && std::string{argv[1]} == "url-selftest")
        return probe_url_selftest();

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

    if (argc > 2 && std::string{argv[1]} == "raw-path")
        return probe_raw_path(argv[2]);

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

    if (argc > 2 && std::string{argv[1]} == "folder-create")
        return probe_folder_create(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "folder-delete")
        return probe_folder_delete(argv[2]);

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

    if (argc > 2 && std::string{argv[1]} == "dynamic-pages-raw")
        return probe_dynamic_pages_raw(argv[2], argc > 3 ? argv[3] : "",
                                      argc > 4 ? argv[4] : "modules",
                                      argc > 5 ? argv[5] : "");

    if (argc > 2 && std::string{argv[1]} == "dynamic-page-parse")
        return probe_dynamic_page_parse(argv[2], argc > 3 ? argv[3] : "");

    if (argc > 2 && std::string{argv[1]} == "dynamic-cover-check")
        return probe_dynamic_cover_check(argv[2], argc > 3 ? argv[3] : "");

    if (argc > 2 && std::string{argv[1]} == "dynamic-feed-check")
        return probe_dynamic_feed_check(argv[2], argc > 3 ? argv[3] : "",
                                        argc > 4 ? std::atoi(argv[4]) : 5,
                                        argc > 5 && std::string{argv[5]} == "force");

    if (argc > 2 && std::string{argv[1]} == "dynamic-module-raw")
        return probe_dynamic_module_raw(argv[2]);

    if (argc > 2 && std::string{argv[1]} == "dynamic-module-items-raw")
        return probe_dynamic_module_items_raw(argv[2]);

    const std::string album_id = argc > 1 ? argv[1] : "77640617";

    TokenStore tokens;
    if (!tokens.load() || !tokens.ensure_fresh()) {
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
