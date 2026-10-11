#include "playlist_controller.h"

#include "controllers/library_controller.h"
#include "controllers/library_pages_controller.h"
#include "core/tidal/json.h"
#include "core/tidal/routes.h"

#include <simdjson.h>

#include <optional>
#include <utility>

namespace slidal {

PlaylistController::PlaylistController(tidal::TidalClient &client,
                                       slint::ComponentHandle<MainWindow> window,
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
    if (editor.get_busy() || editor.get_name().empty())
        return;

    editor.set_busy(true);
    editor.set_error(slint::SharedString{});

    if (editor.get_editing())
        edit_playlist(std::string{editor.get_name()}, std::string{editor.get_description()},
                      editor.get_is_public());
    else
        create_playlist(std::string{editor.get_name()}, std::string{editor.get_description()});
}

void PlaylistController::create_playlist(std::string name, std::string description)
{
    std::string attributes = "{\"name\":\"" + tidal::json::escape_json(name) + "\"";
    if (!description.empty())
        attributes += ",\"description\":\"" + tidal::json::escape_json(description) + "\"";
    attributes += "}";

    client_.mutate_json<std::string>(
        tidal::http_method::post, tidal::routes::playlist_create(), {},
        "{\"data\":{\"type\":\"playlists\",\"attributes\":" + attributes + "}}",
        [](simdjson::dom::element root) -> std::optional<std::string>
        {
            simdjson::dom::element data;
            const char *id = nullptr;
            if (root["data"].get(data) != simdjson::SUCCESS
                || data["id"].get_c_str().get(id) != simdjson::SUCCESS)
                return std::nullopt;
            return std::string{id};
        },
        [this](std::string playlist_id)
        {
            auto &editor = window_->global<PlaylistEditor>();
            editor.set_busy(false);
            editor.set_visible(false);
            library_.refresh();
        },
        [this](tidal::Error error)
        {
            auto &editor = window_->global<PlaylistEditor>();
            editor.set_busy(false);
            editor.set_error(slint::SharedString{error.message.empty()
                                                     ? "Could not create playlist"
                                                     : error.message});
        });
}

void PlaylistController::edit_playlist(std::string name, std::string description, bool is_public)
{
    const std::string playlist_id{window_->global<PlaylistView>().get_playlist_id()};
    const std::string body =
        "{\"data\":{\"type\":\"playlists\",\"id\":\"" + playlist_id + "\",\"attributes\":{"
        "\"name\":\"" + tidal::json::escape_json(name)
        + "\",\"description\":\"" + tidal::json::escape_json(description)
        + "\",\"accessType\":\"" + (is_public ? "PUBLIC" : "UNLISTED") + "\"}}}";

    client_.mutate_json<tidal::Playlist>(
        tidal::http_method::patch, tidal::routes::playlist(playlist_id), {}, body,
        tidal::parse_playlist_detail,
        [this](tidal::Playlist playlist)
        {
            auto &editor = window_->global<PlaylistEditor>();
            editor.set_busy(false);
            editor.set_visible(false);
            library_.update_playlist(playlist);
        },
        [this](tidal::Error error)
        {
            auto &editor = window_->global<PlaylistEditor>();
            editor.set_busy(false);
            editor.set_error(slint::SharedString{error.message.empty()
                                                     ? "Could not save playlist"
                                                     : error.message});
        });
}

void PlaylistController::toggle_visibility()
{
    auto &view = window_->global<PlaylistView>();
    const std::string playlist_id{view.get_playlist_id()};
    if (playlist_id.empty())
        return;

    const bool is_public = !view.get_is_public();
    const std::string body =
        "{\"data\":{\"type\":\"playlists\",\"id\":\"" + playlist_id + "\",\"attributes\":{"
        "\"accessType\":\"" + (is_public ? "PUBLIC" : "UNLISTED") + "\"}}}";

    client_.mutate_json<tidal::Playlist>(
        tidal::http_method::patch, tidal::routes::playlist(playlist_id), {}, body,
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
        tidal::http_method::del, tidal::routes::playlist(playlist_id), {}, "",
        [](simdjson::dom::element) { return std::optional<bool>{true}; },
        [this](bool)
        {
            library_.refresh();
            library_pages_.open("library-playlists");
        },
        [this](tidal::Error error) { notify_failure(error, "Could not delete playlist"); });
}

void PlaylistController::notify_failure(const tidal::Error &error, std::string_view fallback)
{
    auto &notifier = window_->global<Notifier>();
    notifier.set_message(slint::SharedString{error.message.empty() ? std::string{fallback}
                                                                   : error.message});
    notifier.set_visible(true);
}

} // namespace slidal
