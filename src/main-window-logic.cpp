#include "main-window-logic.h"

#include "core/clipboard.h"
#include "core/tidal/auth.h"
#include "core/tidal/config.h"
#include "core/tidal/json.h"

#include <saucer/smartview.hpp>
#include <saucer/window.hpp>

#include <coco/stray/stray.hpp>

#include <charconv>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace slidal {

namespace {

constexpr const char *k_home_nav_id    = "music";
constexpr const char *k_explore_nav_id = "explore";
constexpr const char *k_uploads_nav_id = "uploads";
constexpr const char *k_home_page_id   = "home";

std::optional<int> parse_track_id(const std::string &id)
{
    int value = 0;
    const auto result = std::from_chars(id.data(), id.data() + id.size(), value);
    if (result.ec != std::errc{} || result.ptr != id.data() + id.size())
        return std::nullopt;
    return value;
}

void dispatch_to_ui(std::function<void()> fn)
{
    try {
        slint::invoke_from_event_loop(std::move(fn));
    } catch (...) {
    }
}

class LoginService
{
  public:
    static LoginService &instance()
    {
        static LoginService service;
        return service;
    }

    void open(std::string url, std::shared_ptr<tidal::Session> session, std::function<void(bool)> done)
    {
        start();

        app_->post(
            [this, url = std::move(url), session = std::move(session), done = std::move(done)]
            {
                auto window = saucer::window::create(app_).value();
                window->set_title("Login");

                auto webview = std::move(saucer::smartview::create({.window = window})).value();
                webview.on<saucer::webview::event::navigate>(
                    [this, session, done](const saucer::navigation &navigation) -> saucer::policy
                    {
                        const std::string target = navigation.url().string();
                        if (target.rfind(tidal::config::redirect_uri, 0) != 0)
                            return saucer::policy::allow;

                        if (auto code = tidal::extract_code(target))
                            session->code = std::move(*code);

                        done(!session->code.empty());
                        close();
                        return saucer::policy::block;
                    });

                window->on<saucer::window::event::closed>(
                    [this, session, done]
                    {
                        if (session->code.empty())
                            done(false);
                        close();
                    });

                window_  = std::move(window);
                webview_.emplace(std::move(webview));

                webview_->set_url(url);
                window_->show();
            });
    }

  private:
    LoginService() = default;

    ~LoginService()
    {
        if (!app_)
            return;

        // saucer windows must be torn down on their own loop, which then has to
        // be stopped and joined before this object can die.
        webview_.reset();
        window_.reset();
        app_->quit();

        if (thread_.joinable())
            thread_.join();
    }

    void start()
    {
        if (app_)
            return;

        std::promise<void> ready;
        auto signal = ready.get_future();

        thread_ = std::thread(
            [this, &ready]
            {
                auto app = std::move(saucer::application::create({.id = "slidal-login",
                                                                  .quit_on_last_window_closed = false}))
                               .value();
                app_ = std::addressof(app);
                ready.set_value();
                app_->run([](saucer::application *) -> coco::stray { co_return; });
            });

        signal.wait();
    }

    void close()
    {
        app_->post(
            [this]
            {
                webview_.reset();
                window_.reset();
            });
    }

    saucer::application *app_{};
    std::thread thread_;
    std::shared_ptr<saucer::window> window_;
    std::optional<saucer::smartview> webview_;
};

} // namespace

MainWindowLogic::MainWindowLogic(slint::ComponentHandle<MainWindow> window)
    : window_(std::move(window)),
      client_(tokens_, dispatch_to_ui),
      favorites_(client_),
      covers_(dispatch_to_ui),
      library_(client_, favorites_, covers_, window_),
      library_pages_(client_, favorites_, covers_, window_),
      playlists_(client_, window_, library_, library_pages_),
      albums_(client_, favorites_, covers_, window_),
      artists_(client_, favorites_, covers_, window_),
      search_(client_, favorites_, covers_, window_),
      player_(client_, favorites_, covers_, dispatch_to_ui, window_),
      lyrics_(client_, window_),
      home_(client_, covers_, window_),
      explore_(client_, covers_, window_),
      uploads_(client_, covers_, window_)
{
    player_.set_position_sink([this](std::int64_t position) { lyrics_.set_position(position); });
    player_.set_track_sink([this](int track_id) { lyrics_.on_track_changed(track_id); });

    window_->on_open_login([this]() { sign_in(); });
    window_->on_open_profile([this]() { open_profile(); });
    window_->on_logout([this]() { sign_out(); });
    window_->on_share_url([](const slint::SharedString &url) { copy_text_to_clipboard(url); });
    window_->on_activate([this](const slint::SharedString &id) {
        dismiss_search();
        if (std::string_view(id) == k_home_nav_id) {
            open_home();
            return;
        }
        if (std::string_view(id) == k_explore_nav_id) {
            explore_.open();
            return;
        }
        if (std::string_view(id) == k_uploads_nav_id) {
            uploads_.open();
            return;
        }
        library_.select(id);
    });
    window_->on_open_album([this](int album_id, const slint::SharedString &) {
        dismiss_search();
        albums_.open(std::to_string(album_id));
    });
    window_->on_open_artist([this](int artist_id, const slint::SharedString &) {
        dismiss_search();
        artists_.open(std::to_string(artist_id));
    });
    window_->on_open_artist_top_tracks([this] {
        dismiss_search();
        artists_.open_top_tracks(window_->global<ArtistView>().get_artist_id());
    });
    window_->on_open_card([this](int kind, const slint::SharedString &id) {
        dismiss_search();
        if (kind == 0)
            albums_.open(id);
        else if (kind == 1)
            artists_.open(id);
        else if (kind == 2)
            library_.select(id);
        else if (kind == 4)
            library_pages_.open_folder(id);
    });
    window_->on_search_requested(
        [this](const slint::SharedString &query) { search_.request(query); });
    window_->on_search_cleared([this]() { search_.clear(); });
    window_->on_search_hit([this](int kind, const slint::SharedString &id) {
        if (kind == 0)
            albums_.open(id);
        else if (kind == 1)
            artists_.open(id);
        else if (kind == 2)
            library_.select(id);
        else if (kind == 3)
            if (const auto track = search_.hit_track(id))
                player_.play_track(*track);
    });
    window_->on_open_search_results(
        [this](const slint::SharedString &query) {
            dismiss_search();
            search_.open_results(query);
        });
    window_->on_open_library([this](const slint::SharedString &id) {
        dismiss_search();
        library_pages_.open(id);
    });
    window_->on_move_playlist_to_folder(
        [this](const slint::SharedString &playlist_id, const slint::SharedString &folder_id) {
            playlists_.move_to_folder(std::string{playlist_id}, std::string{folder_id});
        });
    window_->on_remove_playlist_from_folder(
        [this](const slint::SharedString &playlist_id, const slint::SharedString &folder_id) {
            playlists_.remove_from_folder(std::string{playlist_id}, std::string{folder_id});
        });
    window_->on_open_playlist([this](const slint::SharedString &id, const slint::SharedString &) {
        dismiss_search();
        library_.select(id);
    });
    window_->on_toggle_track_favorite([this](int track_id) {
        favorites_.toggle(tidal::fav_kind::track, std::to_string(track_id), favorite_done());
    });
    window_->on_toggle_album_favorite([this] {
        favorites_.toggle(tidal::fav_kind::album,
                          std::string{window_->global<AlbumView>().get_album_id()},
                          favorite_done());
    });
    window_->on_toggle_artist_follow([this] {
        favorites_.toggle(tidal::fav_kind::artist,
                          std::string{window_->global<ArtistView>().get_artist_id()},
                          favorite_done());
    });
    window_->on_toggle_playlist_favorite([this] {
        favorites_.toggle(tidal::fav_kind::playlist,
                          std::string{window_->global<PlaylistView>().get_playlist_id()},
                          favorite_done());
    });
    window_->on_toggle_playlist_visibility([this] { playlists_.toggle_visibility(); });

    favorites_.set_on_change(
        [this](tidal::fav_kind kind, const std::string &id, bool favorite)
        {
            switch (kind) {
            case tidal::fav_kind::track: {
                const auto track_id = parse_track_id(id);
                if (!track_id)
                    return;
                albums_.set_track_favorite(*track_id, favorite);
                artists_.set_track_favorite(*track_id, favorite);
                search_.set_track_favorite(*track_id, favorite);
                library_.set_track_favorite(*track_id, favorite);
                library_pages_.set_track_favorite(*track_id, favorite);
                player_.set_track_favorite(*track_id, favorite);
                break;
            }
            case tidal::fav_kind::album:
                albums_.set_album_favorite(id, favorite);
                break;
            case tidal::fav_kind::artist:
                artists_.set_following(id, favorite);
                break;
            case tidal::fav_kind::playlist:
                library_.set_playlist_favorite(id, favorite);
                break;
            }
        });
    favorites_.set_on_hydrated(
        [this](tidal::fav_kind)
        {
            albums_.refresh_favorites();
            artists_.refresh_favorites();
            search_.refresh_favorites();
            library_.refresh_favorites();
            library_pages_.refresh_favorites();
            player_.refresh_favorite();
        });

    window_->global<LibraryAlbumsView>().on_columns_changed(
        [this](int columns) { library_pages_.set_columns(LibraryPagesController::k_kind_albums, columns); });
    window_->global<LibraryAlbumsView>().on_filter_changed(
        [this](const slint::SharedString &text) {
            library_pages_.set_filter(LibraryPagesController::k_kind_albums, std::string{text});
        });
    window_->global<LibraryProfilesView>().on_columns_changed(
        [this](int columns) { library_pages_.set_columns(LibraryPagesController::k_kind_profiles, columns); });
    window_->global<LibraryProfilesView>().on_filter_changed(
        [this](const slint::SharedString &text) {
            library_pages_.set_filter(LibraryPagesController::k_kind_profiles, std::string{text});
        });
    window_->global<LibraryPlaylistsView>().on_columns_changed(
        [this](int columns) { library_pages_.set_columns(LibraryPagesController::k_kind_playlists, columns); });
    window_->global<LibraryPlaylistsView>().on_filter_changed(
        [this](const slint::SharedString &text) {
            library_pages_.set_filter(LibraryPagesController::k_kind_playlists, std::string{text});
        });
    window_->global<LibraryFolderView>().on_columns_changed(
        [this](int columns) { library_pages_.set_columns(LibraryPagesController::k_kind_folder, columns); });
    window_->global<LibraryFolderView>().on_filter_changed(
        [this](const slint::SharedString &text) {
            library_pages_.set_filter(LibraryPagesController::k_kind_folder, std::string{text});
        });

    restore_session();
}

MainWindowLogic::~MainWindowLogic() = default;

void MainWindowLogic::restore_session()
{
    client_.authenticate(
        [this](bool authenticated)
        {
            window_->set_is_logged_in(authenticated);
            if (authenticated) {
                library_.refresh();
                favorites_.hydrate();
                open_home();
            }
        });
}

void MainWindowLogic::open_home()
{
    window_->global<Library>().set_active_id(slint::SharedString{k_home_nav_id});
    home_.open();
}

void MainWindowLogic::sign_in()
{
    if (window_->get_login_busy() || window_->get_login_result_visible())
        return;

    auto session               = std::make_shared<tidal::Session>();
    session->verifier          = tidal::generate_code_verifier();
    session->client_unique_key = tidal::generate_uuid();

    auto url = tidal::build_authorize_url(tidal::config::client_id, tidal::config::redirect_uri, tidal::config::scope, session->client_unique_key,
                                          tidal::generate_code_challenge(session->verifier));

    window_->set_is_logged_in(false);
    window_->set_login_busy(true);

    auto weak = slint::ComponentWeakHandle<MainWindow>(window_);
    LoginService::instance().open(std::move(url), session,
                                  [this, weak, session](bool succeeded)
                                  {
                                      bool authenticated = false;
                                      if (succeeded) {
                                          if (auto tokens = tidal::exchange_code(
                                                  session->code, session->verifier, session->client_unique_key,
                                                  tidal::config::client_id, tidal::config::redirect_uri, tidal::config::scope)) {
                                              tokens_.store(*tokens);
                                              authenticated = true;
                                          }
                                      }
                                      try {
                                          slint::invoke_from_event_loop(
                                              [this, weak, authenticated]
                                              {
                                                  if (auto window = weak.lock()) {
                                                      (*window)->set_is_logged_in(authenticated);
                                                      (*window)->set_login_busy(false);
                                                      (*window)->set_login_result_visible(true);
                                                  }
                                                  if (authenticated) {
                                                      library_.refresh();
                                                      favorites_.hydrate();
                                                      open_home();
                                                  }
                                              });
                                      } catch (...) {
                                      }
                                  });
}

void MainWindowLogic::open_profile()
{
    auto parse_artist_id = [](const simdjson::dom::element &root) -> std::optional<std::string>
    {
        auto data = tidal::json::field(root, "data");
        if (!data)
            return std::nullopt;
        auto relationships = tidal::json::field(*data, "relationships");
        auto artist = relationships ? tidal::json::field(*relationships, "artist") : std::nullopt;
        auto target = artist ? tidal::json::field(*artist, "data") : std::nullopt;
        if (!target)
            return std::string{};
        std::string id = tidal::json::str(*target, "id");
        if (id.empty())
            return std::nullopt;
        return id;
    };

    client_.get_json<std::string>(
        tidal::routes::me_user(), {{"include", "artist"}}, parse_artist_id,
        [this](std::string artist_id)
        {
            if (artist_id.empty()) {
                auto &notifier = window_->global<Notifier>();
                notifier.set_message(slint::SharedString{"This account has no artist profile"});
                notifier.set_visible(true);
                return;
            }
            artists_.open(artist_id);
        },
        [this](const tidal::Error &)
        {
            auto &notifier = window_->global<Notifier>();
            notifier.set_message(slint::SharedString{"Could not open artist profile"});
            notifier.set_visible(true);
        });
}

std::function<void(std::optional<tidal::Error>)> MainWindowLogic::favorite_done()
{
    return [this](std::optional<tidal::Error> error)
    {
        if (error)
            notify_favorite_error(*error);
    };
}

void MainWindowLogic::notify_favorite_error(const tidal::Error &error)
{
    auto &notifier = window_->global<Notifier>();
    notifier.set_message(slint::SharedString{error.message.empty()
                                                 ? "Could not update favorites"
                                                 : error.message});
    notifier.set_visible(true);
}

void MainWindowLogic::dismiss_search()
{
    window_->global<SearchView>().set_visible(false);
}

void MainWindowLogic::sign_out()
{
    tokens_.clear();
    favorites_.clear();
    library_.clear();
    home_.clear();
    explore_.clear();
    uploads_.clear();
    window_->global<Navigation>().set_page(slint::SharedString{k_home_page_id});
    window_->global<Library>().set_active_id(slint::SharedString{k_home_nav_id});
    window_->set_is_logged_in(false);
}

} // namespace slidal
