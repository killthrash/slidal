#include "playlist_controller.h"

#include "controllers/library_controller.h"
#include "controllers/library_pages_controller.h"
#include "core/tidal/json.h"
#include "core/tidal/routes.h"

#include <simdjson.h>

#include <optional>
#include <utility>

namespace slidal {

namespace {

std::optional<std::string> parse_created_id(simdjson::dom::element root)
{
    simdjson::dom::element data;
    const char *id = nullptr;
    if (root["data"].get(data) != simdjson::SUCCESS
        || data["id"].get_c_str().get(id) != simdjson::SUCCESS)
        return std::nullopt;
    return std::string{id};
}

std::optional<bool> parse_ok(simdjson::dom::element)
{
    return true;
}

std::optional<std::string> playlist_ref_body(const std::string &playlist_id)
{
    return tidal::json::emit([&](tidal::json::Writer &w) {
        w.arr("data", [&](tidal::json::Writer &data) {
            data.obj_item([&](tidal::json::Writer &ref) {
                ref.kv("type", "playlists");
                ref.kv("id", playlist_id);
            });
        });
    });
}

} // namespace

PlaylistController::PlaylistController(tidal::TidalClient &client,
                                       slint::ComponentHandle<AppWindow> window,
                                       LibraryController &library,
                                       LibraryPagesController &library_pages)
    : client_(client), window_(std::move(window)), library_(library), library_pages_(library_pages)
{
    window_->global<PlaylistEditor>().on_confirmed([this] { confirm_editor(); });
    window_->global<ConfirmDialog>().on_confirmed([this] { confirm_delete(); });
}

void PlaylistController::confirm_editor()
{
    auto &editor = window_->global<PlaylistEditor>();
    if (editor.get_busy())
        return;

    if (editor.get_folder_mode()) {
        if (editor.get_name().empty())
            return;
        create_folder(std::string{editor.get_name()});
        return;
    }

    if (editor.get_name().empty())
        return;

    if (editor.get_editing())
        edit_playlist(std::string{editor.get_name()}, std::string{editor.get_description()},
                      editor.get_is_public());
    else
        create_playlist(std::string{editor.get_name()}, std::string{editor.get_description()},
                        std::string{editor.get_folder_id()});
}

void PlaylistController::create_playlist(std::string name, std::string description,
                                         std::string folder_id)
{
    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.obj("data", [&](tidal::json::Writer &d) {
            d.kv("type", "playlists");
            d.obj("attributes", [&](tidal::json::Writer &a) {
                a.kv("name", name);
                a.kv_if("description", !description.empty(), description);
            });
        });
    });
    if (!body)
        return fail_editor("Could not create playlist",
                           tidal::Error{0, "serialize", "Could not build request body"});

    client_.mutate_json<std::string>(
        tidal::http_method::post, tidal::routes::playlist_create(), {}, *body, parse_created_id,
        [this, folder_id = std::move(folder_id)](std::string playlist_id)
        {
            auto &editor = window_->global<PlaylistEditor>();
            editor.set_busy(false);
            editor.set_visible(false);

            if (folder_id.empty()) {
                refresh_views();
                return;
            }
            add_to_folder(std::move(playlist_id), folder_id, [this] { refresh_views(); });
        },
        [this](tidal::Error error) { fail_editor("Could not create playlist", error); });
}

void PlaylistController::create_folder(std::string name)
{
    auto &editor = window_->global<PlaylistEditor>();
    editor.set_busy(true);
    editor.set_error(slint::SharedString{});

    with_collection_id(
        [this, name = std::move(name)](std::string collection_id)
        {
            const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
                w.obj("data", [&](tidal::json::Writer &d) {
                    d.kv("type", "userCollectionFolders");
                    d.obj("attributes", [&](tidal::json::Writer &a) {
                        a.kv("name", name);
                    });
                    d.obj("relationships", [&](tidal::json::Writer &r) {
                        r.obj("userCollection", [&](tidal::json::Writer &uc) {
                            uc.obj("data", [&](tidal::json::Writer &d2) {
                                d2.kv("type", "userCollectionPlaylists");
                                d2.kv("id", collection_id);
                            });
                        });
                    });
                });
            });
            if (!body)
                return fail_editor("Could not create folder",
                                   tidal::Error{0, "serialize", "Could not build request body"});

            client_.mutate_json<std::string>(
                tidal::http_method::post, tidal::routes::folder_create(), {}, *body,
                parse_created_id,
                [this](std::string)
                {
                    auto &editor = window_->global<PlaylistEditor>();
                    editor.set_busy(false);
                    editor.set_visible(false);
                    refresh_views();
                },
                [this](tidal::Error error) { fail_editor("Could not create folder", error); });
        },
        [this](tidal::Error error) { fail_editor("Could not create folder", error); });
}

void PlaylistController::with_collection_id(std::function<void(std::string)> on_ready,
                                            std::function<void(tidal::Error)> on_error)
{
    if (!collection_id_.empty()) {
        on_ready(collection_id_);
        return;
    }

    client_.get_json<std::string>(
        tidal::routes::user_collection_playlists(), {}, parse_created_id,
        [this, on_ready = std::move(on_ready)](std::string id)
        {
            collection_id_ = std::move(id);
            on_ready(collection_id_);
        },
        std::move(on_error));
}

void PlaylistController::move_to_folder(std::string playlist_id, std::string folder_id)
{
    if (playlist_id.empty() || folder_id.empty())
        return;

    add_to_folder(std::move(playlist_id), std::move(folder_id), [this] { refresh_views(); });
}

void PlaylistController::remove_from_folder(std::string playlist_id, std::string folder_id)
{
    if (playlist_id.empty() || folder_id.empty())
        return;

    const auto body = playlist_ref_body(playlist_id);
    if (!body)
        return notify_failure(tidal::Error{0, "serialize", "Could not build request body"}, {});

    client_.mutate_json<bool>(
        tidal::http_method::del, tidal::routes::folder_items(folder_id), {}, *body, parse_ok,
        [this](bool) { refresh_views(); },
        [this](tidal::Error error) { notify_failure(error, "Could not remove playlist"); });
}

void PlaylistController::add_to_folder(std::string playlist_id, std::string folder_id,
                                       std::function<void()> on_done)
{
    const auto body = playlist_ref_body(playlist_id);
    if (!body)
        return notify_failure(tidal::Error{0, "serialize", "Could not build request body"}, {});

    client_.mutate_json<bool>(
        tidal::http_method::post, tidal::routes::folder_items(folder_id), {}, *body, parse_ok,
        [on_done = std::move(on_done)](bool) { on_done(); },
        [this](tidal::Error error) { notify_failure(error, "Could not move playlist"); });
}

void PlaylistController::refresh_views()
{
    library_.refresh();
    library_pages_.refresh_current();
}

void PlaylistController::edit_playlist(std::string name, std::string description, bool is_public)
{
    const std::string playlist_id{window_->global<PlaylistView>().get_playlist_id()};
    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.obj("data", [&](tidal::json::Writer &d) {
            d.kv("type", "playlists");
            d.kv("id", playlist_id);
            d.obj("attributes", [&](tidal::json::Writer &a) {
                a.kv("name", name);
                a.kv("description", description);
                a.kv("accessType", is_public ? "PUBLIC" : "UNLISTED");
            });
        });
    });
    if (!body)
        return fail_editor("Could not save playlist",
                           tidal::Error{0, "serialize", "Could not build request body"});

    client_.mutate_json<tidal::Playlist>(
        tidal::http_method::patch, tidal::routes::playlist(playlist_id), {}, *body,
        tidal::parse_playlist_detail,
        [this](tidal::Playlist playlist)
        {
            auto &editor = window_->global<PlaylistEditor>();
            editor.set_busy(false);
            editor.set_visible(false);
            library_.update_playlist(playlist);
        },
        [this](tidal::Error error) { fail_editor("Could not save playlist", error); });
}

void PlaylistController::toggle_visibility()
{
    auto &view = window_->global<PlaylistView>();
    const std::string playlist_id{view.get_playlist_id()};
    if (playlist_id.empty())
        return;

    const bool is_public = !view.get_is_public();
    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.obj("data", [&](tidal::json::Writer &d) {
            d.kv("type", "playlists");
            d.kv("id", playlist_id);
            d.obj("attributes", [&](tidal::json::Writer &a) {
                a.kv("accessType", is_public ? "PUBLIC" : "UNLISTED");
            });
        });
    });
    if (!body)
        return notify_failure(tidal::Error{0, "serialize", "Could not build request body"}, {});

    client_.mutate_json<tidal::Playlist>(
        tidal::http_method::patch, tidal::routes::playlist(playlist_id), {}, *body,
        tidal::parse_playlist_detail,
        [this](tidal::Playlist playlist)
        {
            window_->global<PlaylistView>().set_is_public(playlist.access_type == "PUBLIC");
        },
        [this](tidal::Error error) { notify_failure(error, "Could not update visibility"); });
}

void PlaylistController::confirm_delete()
{
    const std::string playlist_id{window_->global<PlaylistView>().get_playlist_id()};
    if (playlist_id.empty())
        return;

    client_.mutate_json<bool>(
        tidal::http_method::del, tidal::routes::playlist(playlist_id), {}, "", parse_ok,
        [this](bool)
        {
            refresh_views();
            window_->global<Navigation>().set_page(slint::SharedString{"home"});
            window_->global<Library>().set_active_id(slint::SharedString{"music"});
        },
        [this](tidal::Error error) { notify_failure(error, "Could not delete playlist"); });
}

void PlaylistController::fail_editor(std::string_view fallback, const tidal::Error &error)
{
    auto &editor = window_->global<PlaylistEditor>();
    editor.set_busy(false);
    editor.set_error(slint::SharedString{error.message.empty() ? std::string{fallback}
                                                               : error.message});
}

void PlaylistController::notify_failure(const tidal::Error &error, std::string_view fallback)
{
    auto &notifier = window_->global<Notifier>();
    notifier.set_message(slint::SharedString{error.message.empty() ? std::string{fallback}
                                                                  : error.message});
    notifier.set_visible(true);
}

} // namespace slidal
