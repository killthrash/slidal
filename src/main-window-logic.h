#pragma once

#include "app-window.h"

#include "controllers/album_controller.h"
#include "controllers/artist_controller.h"
#include "controllers/cover_loader.h"
#include "controllers/explore_controller.h"
#include "controllers/home_controller.h"
#include "controllers/library_controller.h"
#include "controllers/library_pages_controller.h"
#include "controllers/lyrics_controller.h"
#include "controllers/player_controller.h"
#include "controllers/playlist_controller.h"
#include "controllers/search_controller.h"
#include "controllers/uploads_controller.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/token_store.h"

namespace slidal {

class MainWindowLogic {
public:
    explicit MainWindowLogic(slint::ComponentHandle<MainWindow> window);
    ~MainWindowLogic();

    MainWindowLogic(const MainWindowLogic &) = delete;
    MainWindowLogic &operator=(const MainWindowLogic &) = delete;

private:
    void restore_session();
    void open_home();
    void sign_in();
    void open_profile();
    void sign_out();
    void dismiss_search();
    [[nodiscard]] std::function<void(std::optional<tidal::Error>)> favorite_done();
    void notify_favorite_error(const tidal::Error &error);

    slint::ComponentHandle<MainWindow> window_;
    tidal::TokenStore tokens_;
    tidal::TidalClient client_;
    tidal::FavoritesService favorites_;
    CoverLoader covers_;
    LibraryController library_;
    LibraryPagesController library_pages_;
    PlaylistController playlists_;
    AlbumController albums_;
    ArtistController artists_;
    SearchController search_;
    PlayerController player_;
    LyricsController lyrics_;
    HomeController home_;
    ExploreController explore_;
    UploadsController uploads_;
};

} // namespace slidal
