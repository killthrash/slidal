#pragma once

#include "app-window.h"

#include "core/tidal/client.h"
#include "core/tidal/models.h"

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

private:
    void confirm_editor();
    void confirm_delete();
    void create_playlist(std::string name, std::string description);
    void edit_playlist(std::string name, std::string description, bool is_public);
    void notify_failure(const tidal::Error &error, std::string_view fallback);

    tidal::TidalClient &client_;
    slint::ComponentHandle<MainWindow> window_;
    LibraryController &library_;
    LibraryPagesController &library_pages_;
};

} // namespace slidal
