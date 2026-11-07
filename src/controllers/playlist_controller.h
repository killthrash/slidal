#pragma once

#include "app-window.h"

#include "core/tidal/client.h"
#include "core/tidal/models.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace slidal {

class CoverLoader;
class LibraryController;
class LibraryPagesController;

class PlaylistController {
public:
    PlaylistController(tidal::TidalClient &client, slint::ComponentHandle<AppWindow> window,
                       LibraryController &library, LibraryPagesController &library_pages,
                       CoverLoader &covers);

    void move_to_folder(std::string playlist_id, std::string folder_id);
    void remove_from_folder(std::string playlist_id, std::string folder_id);
    void clear();
    void open_playlist_picker(int track_id, std::string title, bool is_video);
    void choose_playlist(std::string playlist_id);
    void remove_track(int track_id, std::string item_id);

private:
    void open_invite_dialog();
    void create_invite();
    void revoke_invite();
    void open_join_dialog();
    void join_with_code(std::string code);
    void fetch_picker_page(std::uint64_t generation, std::string cursor);
    void add_track_to_playlist(std::string playlist_id, int track_id, bool allow_duplicates,
                               bool is_video);
    void confirm_duplicate_add();
    void handle_confirm();
    void confirm_editor();
    void confirm_folder_editor();
    void confirm_delete();
    void choose_cover();
    void seed_edit_cover();
    void create_playlist(std::string name, std::string description, std::string folder_id,
                         bool is_public, std::string cover_path);
    void edit_playlist(std::string name, std::string description, bool is_public,
                       std::string cover_path);
    void upload_cover(const std::string &playlist_id, const std::string &path,
                      std::function<void()> on_done,
                      std::function<void(tidal::Error)> on_error);
    void wait_for_artwork(const std::string &playlist_id, const std::string &artwork_id,
                          int attempts, std::function<void()> on_done,
                          std::function<void(tidal::Error)> on_error);
    void attach_cover(const std::string &playlist_id, const std::string &artwork_id,
                      std::function<void()> on_done,
                      std::function<void(tidal::Error)> on_error);
    void finish_create(std::string playlist_id, std::string folder_id);
    void create_folder(std::string name);
    void add_to_folder(std::string playlist_id, std::string folder_id, std::function<void()> on_done);
    void with_collection_id(std::function<void(std::string)> on_ready,
                            std::function<void(tidal::Error)> on_error);
    void refresh_views();
    void fail_editor(std::string_view fallback, const tidal::Error &error);
    void fail_folder_editor(std::string_view fallback, const tidal::Error &error);
    void notify_failure(const tidal::Error &error, std::string_view fallback);

    tidal::TidalClient &client_;
    slint::ComponentHandle<AppWindow> window_;
    LibraryController &library_;
    LibraryPagesController &library_pages_;
    CoverLoader &covers_;
    std::string collection_id_;
    std::uint64_t picker_generation_{0};
    std::shared_ptr<slint::VectorModel<PlaylistRef>> picker_model_;
    std::string duplicate_playlist_id_;
    int duplicate_track_id_{0};
    bool duplicate_is_video_{false};
    tidal::PlaylistShare invite_share_;
    std::string invite_playlist_id_;
    std::jthread cover_io_;
};

} // namespace slidal
