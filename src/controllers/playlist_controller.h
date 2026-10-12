#pragma once

#include "app-window.h"

#include "core/tidal/client.h"
#include "core/tidal/models.h"

#include <functional>
#include <string>
#include <string_view>

namespace slidal {

class LibraryController;
class LibraryPagesController;

class PlaylistController {
public:
    PlaylistController(tidal::TidalClient &client, slint::ComponentHandle<MainWindow> window,
                       LibraryController &library, LibraryPagesController &library_pages);

    void toggle_visibility();
    void move_to_folder(std::string playlist_id, std::string folder_id);
    void remove_from_folder(std::string playlist_id, std::string folder_id);

private:
    void confirm_editor();
    void confirm_delete();
    void create_playlist(std::string name, std::string description, std::string folder_id);
    void edit_playlist(std::string name, std::string description, bool is_public);
    void create_folder(std::string name);
    void add_to_folder(std::string playlist_id, std::string folder_id, std::function<void()> on_done);
    void with_collection_id(std::function<void(std::string)> on_ready,
                            std::function<void(tidal::Error)> on_error);
    void refresh_views();
    void fail_editor(std::string_view fallback, const tidal::Error &error);
    void notify_failure(const tidal::Error &error, std::string_view fallback);

    tidal::TidalClient &client_;
    slint::ComponentHandle<MainWindow> window_;
    LibraryController &library_;
    LibraryPagesController &library_pages_;
    std::string collection_id_;
};

} // namespace slidal
