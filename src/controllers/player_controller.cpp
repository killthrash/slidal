#include "player_controller.h"

#include "core/audio/dash_stream.h"
#include "core/audio/flac_decoder.h"
#include "core/audio/fmp4_decoder.h"
#include "core/audio/stream_source.h"
#include "core/clipboard.h"
#include "core/tidal/json_api.h"
#include "core/tidal/playback.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <numeric>
#include <string>
#include <unordered_map>
#include <utility>

namespace slidal {

namespace {

constexpr int k_song_cover_size = 80;

constexpr std::uint64_t k_restart_threshold_ms = 3000;
constexpr std::uint64_t k_prefetch_remaining_ms = 30000;
constexpr std::size_t k_history_limit = 50;
constexpr std::size_t k_queue_cover_hydrate_limit = 200;
constexpr int k_max_consecutive_failures = 3;

std::unique_ptr<audio::AudioDecoder> make_decoder(const tidal::ResolvedTrack &resolved)
{
    if (resolved.is_dash()) {
        auto stream = std::make_shared<audio::DashStream>(resolved.dash_segments);
        return std::make_unique<audio::Fmp4Decoder>(stream, resolved.dash_segments,
                                                    resolved.dash_segment_starts_ms,
                                                    resolved.dash_duration_ms);
    }
    auto stream = std::make_shared<audio::HttpStream>(resolved.url, resolved.key, resolved.iv,
                                                      resolved.encrypted);
    return std::make_unique<audio::FlacDecoder>(std::move(stream));
}

std::string failure_reason(const tidal::Error &error)
{
    if (error.status == 401)
        return "Sign-in expired";
    if (error.status == 403 || error.status == 404)
        return "Track unavailable on Tidal";
    if (!error.message.empty())
        return error.message;
    return "Playback failed";
}

RepeatMode next_repeat_mode(RepeatMode mode)
{
    switch (mode) {
    case RepeatMode::Off: return RepeatMode::All;
    case RepeatMode::All: return RepeatMode::One;
    case RepeatMode::One: return RepeatMode::Off;
    }
    return RepeatMode::Off;
}

std::string title_line(const Track &track)
{
    const std::string version{track.version};
    std::string title{track.title};
    if (!version.empty())
        title += " (" + version + ")";
    return title;
}

Track ui_track(const tidal::Track &track)
{
    std::vector<ArtistRef> artists;
    artists.reserve(track.artists.size());
    for (const auto &artist : track.artists)
        artists.push_back(ArtistRef{artist.id, slint::SharedString{artist.name}});

    Track row;
    row.id            = track.id;
    row.title         = slint::SharedString{track.title};
    row.version       = slint::SharedString{track.version};
    row.artists       = std::make_shared<slint::VectorModel<ArtistRef>>(std::move(artists));
    row.album         = slint::SharedString{track.album};
    row.album_id      = track.album_id;
    row.cover_url     = slint::SharedString{tidal::cover_url(track.cover, k_song_cover_size)};
    row.duration      = track.duration;
    row.is_explicit     = track.is_explicit;
    row.is_dolby_atmos  = track.is_dolby_atmos;
    row.track_number    = track.track_number;
    row.disc_number   = track.disc_number;
    row.disc_start    = track.disc_start;
    return row;
}

Song queue_song(const CoverLoader &covers, const Track &track)
{
    Song song;
    song.track = track;
    song.cover = covers.get(track.cover_url);
    return song;
}

} // namespace

PlayerController::PlayerController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                   CoverLoader &covers, Dispatcher dispatch,
                                   SettingsStore &settings,
                                   slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), settings_(settings),
      window_(std::move(window)), engine_(std::move(dispatch))
{
    volume_ = settings_.get().volume;

    auto &player = window_->global<Player>();
    player.set_volume(volume_);
    player.set_is_muted(muted_);

    player.set_queue(queue_model_);
    player.set_history(history_model_);
    player.on_queue_panel_opened([this] { hydrate_queue_covers(); });

    player.on_play_context(
        [this](std::shared_ptr<slint::Model<Song>> songs, int index, const PlayContext &context)
        { play_context(std::move(songs), index, false, context); });
    player.on_play_context_shuffled(
        [this](std::shared_ptr<slint::Model<Song>> songs, int index, const PlayContext &context)
        { play_context(std::move(songs), index, true, context); });
    player.on_toggle_play(
        [this]
        {
            if (engine_.state() == audio::AudioEngine::State::playing)
                engine_.pause();
            else
                engine_.play();
        });
    player.on_next([this] { skip_forward(); });
    player.on_previous([this] { go_back(); });
    player.on_toggle_shuffle([this] { toggle_shuffle(); });
    player.on_cycle_repeat(
        [this]
        {
            repeat_mode_ = next_repeat_mode(repeat_mode_);
            window_->global<Player>().set_repeat_mode(repeat_mode_);
        });
    player.on_toggle_mute(
        [this]
        {
            muted_ = !muted_;
            engine_.set_volume(muted_ ? 0.0f : volume_ / 100.0f);
            window_->global<Player>().set_is_muted(muted_);
        });
    player.on_seek(
        [this](float position)
        {
            engine_.seek_ms(static_cast<std::uint64_t>(
                std::clamp(position, 0.0f, 1.0f) * static_cast<float>(engine_.duration_ms())));
            window_->global<Player>().set_progress(std::clamp(position, 0.0f, 1.0f));
            tick();
        });
    player.on_volume_changed(
        [this](int volume)
        {
            volume_ = volume;
            engine_.set_volume(muted_ ? 0.0f : volume / 100.0f);
            settings_.set_volume(volume);
        });
    player.on_share_track(
        [this](int track_id)
        {
            if (track_id == 0)
                return;
            copy_text_to_clipboard("https://tidal.com/track/" + std::to_string(track_id) + "/u");
            window_->global<Notifier>().invoke_show(slint::SharedString{"Link copied"});
        });
    player.on_play_next(
        [this](const Song &song)
        {
            invalidate_prefetch();
            queue_.insert(queue_.begin(), song.track);
            ++manual_count_;
            insert_queue_rows(0, 1);
        });
    player.on_add_to_queue(
        [this](const Song &song)
        {
            invalidate_prefetch();
            const auto index = static_cast<std::size_t>(manual_count_);
            queue_.insert(queue_.begin() + manual_count_, song.track);
            ++manual_count_;
            insert_queue_rows(index, 1);
        });
    player.on_add_songs_to_queue(
        [this](std::shared_ptr<slint::Model<Song>> songs)
        {
            if (!songs)
                return;
            const int count = static_cast<int>(songs->row_count());
            invalidate_prefetch();
            const auto index = static_cast<std::size_t>(manual_count_);
            std::size_t inserted = 0;
            queue_.reserve(queue_.size() + static_cast<std::size_t>(count));
            for (int i = 0; i < count; ++i)
                if (const auto song = songs->row_data(static_cast<std::size_t>(i))) {
                    queue_.insert(queue_.begin() + manual_count_, song->track);
                    ++inserted;
                }
            manual_count_ += static_cast<int>(inserted);
            insert_queue_rows(index, inserted);
            if (inserted > 0)
                window_->global<Notifier>().invoke_show(slint::SharedString{
                    inserted == 1 ? "1 track added to queue"
                                  : std::to_string(inserted) + " tracks added to queue"});
        });
    player.on_play_history([this](int position) { play_history(position); });
    player.on_queue_jump([this](int position) { play_queue_index(position); });
    player.on_queue_remove([this](int position) { queue_remove(position); });
    player.on_queue_clear([this] { queue_clear(); });
    player.on_history_remove(
        [this](int position)
        {
            if (position < 0 || static_cast<std::size_t>(position) >= history_.size())
                return;
            history_.erase(history_.begin() + position);
            sync_history_model();
        });

    engine_.set_volume(volume_ / 100.0f);
    engine_.set_on_finished([this] { on_finished(); });
    engine_.set_on_advanced([this] { on_advanced(); });
    engine_.set_on_error(
        [this](std::string message) { on_engine_error(std::move(message)); });

    progress_timer_.start(slint::TimerMode::Repeated, std::chrono::milliseconds(250),
                          [this] { tick(); });
}

void PlayerController::play_context(std::shared_ptr<slint::Model<Song>> songs, int index,
                                    bool shuffled_request, const PlayContext &context)
{
    if (!songs || index < 0 || index >= static_cast<int>(songs->row_count()))
        return;

    const auto clicked = songs->row_data(static_cast<std::size_t>(index));
    if (!clicked)
        return;

    auto &player = window_->global<Player>();
    if (player.get_current_track().id == clicked->track.id
        && engine_.state() != audio::AudioEngine::State::stopped) {
        if (engine_.state() == audio::AudioEngine::State::playing)
            engine_.pause();
        else
            engine_.play();
        return;
    }

    if (has_current())
        push_history(current_track());

    if (shuffled_request && !shuffled_) {
        shuffled_ = true;
        player.set_is_shuffled(true);
    }

    std::vector<Track> tracks;
    tracks.reserve(songs->row_count());
    for (int i = 0; i < static_cast<int>(songs->row_count()); ++i)
        if (const auto song = songs->row_data(static_cast<std::size_t>(i)))
            tracks.push_back(song->track);

    context_full_ = tracks;
    preceding_.assign(tracks.begin(), tracks.begin() + index);
    queue_.assign(tracks.begin() + index + 1, tracks.end());
    manual_count_ = 0;
    if (shuffled_)
        std::shuffle(queue_.begin(), queue_.end(), random_);

    rebuild_queue_model();
    player.set_queue_context(context);
    start_track(clicked->track);
}

void PlayerController::play_track(const tidal::Track &track)
{
    if (has_current())
        push_history(current_track());

    invalidate_prefetch();
    queue_.clear();
    preceding_.clear();
    context_full_.assign(1, ui_track(track));
    manual_count_ = 0;
    rebuild_queue_model();
    window_->global<Player>().set_queue_context(PlayContext{});
    start_track(ui_track(track));
}

void PlayerController::play_queue_index(int position)
{
    if (position < 0 || static_cast<std::size_t>(position) >= queue_.size())
        return;

    invalidate_prefetch();
    const auto index = static_cast<std::size_t>(position);
    const Track track = queue_[index];
    const bool manual = manual_count_ > 0 && static_cast<std::size_t>(manual_count_) > index;
    const auto first = manual ? index : static_cast<std::size_t>(manual_count_);
    const auto count = index - first + 1;
    queue_.erase(queue_.begin() + first, queue_.begin() + index + 1);
    if (manual)
        --manual_count_;
    remove_queue_rows(first, count);
    if (has_current())
        push_history(current_track());
    start_track(track);
}

void PlayerController::play_history(int position)
{
    if (position < 0 || static_cast<std::size_t>(position) >= history_.size())
        return;

    invalidate_prefetch();
    const auto index = static_cast<std::size_t>(position);
    const Track track = history_[index];
    history_.erase(history_.begin() + index);
    if (has_current() && current_track().id != track.id)
        push_history(current_track());
    start_track(track);
}

void PlayerController::start_track(const Track &track)
{
    ++generation_;
    prefetched_index_.reset();
    prefetch_in_flight_ = false;
    apply_track(track, generation_);
    resolve(track.id, settings_.get().streaming_quality, generation_);
    sync_history_model();
}

void PlayerController::begin_track_from_queue_front()
{
    const Track track = queue_.front();
    queue_.erase(queue_.begin());
    if (manual_count_ > 0)
        --manual_count_;
    remove_queue_rows(0, 1);
    if (has_current())
        push_history(current_track());
    start_track(track);
}

void PlayerController::refill_context()
{
    queue_.insert(queue_.end(), context_full_.begin(), context_full_.end());
    if (shuffled_)
        std::shuffle(queue_.begin() + manual_count_, queue_.end(), random_);
    rebuild_queue_model();
}

void PlayerController::remove_context_track(int track_id)
{
    const auto found = std::find_if(context_full_.begin(), context_full_.end(),
                                    [track_id](const Track &track)
                                    { return track.id == track_id; });
    if (found != context_full_.end())
        context_full_.erase(found);
}

void PlayerController::go_back()
{
    if (!has_current())
        return;

    if (engine_.position_ms() > k_restart_threshold_ms) {
        engine_.seek_ms(0);
        return;
    }

    Track track;
    bool found = false;
    if (!history_.empty() && is_context_track(history_.back().id)) {
        track = history_.back();
        history_.pop_back();
        found = true;
    } else if (!preceding_.empty()) {
        track = preceding_.back();
        preceding_.pop_back();
        found = true;
    } else if (!history_.empty()) {
        track = history_.back();
        history_.pop_back();
        found = true;
    }
    if (!found)
        return;

    invalidate_prefetch();
    const auto index = static_cast<std::size_t>(manual_count_);
    queue_.insert(queue_.begin() + manual_count_, current_track());
    insert_queue_rows(index, 1);
    start_track(track);
}

bool PlayerController::is_context_track(int track_id) const
{
    return std::any_of(context_full_.begin(), context_full_.end(),
                       [track_id](const Track &track) { return track.id == track_id; });
}

void PlayerController::skip_forward()
{
    if (queue_.empty()) {
        if (repeat_mode_ == RepeatMode::All && !context_full_.empty())
            refill_context();
        else
            return;
    }
    play_queue_index(0);
}

void PlayerController::queue_remove(int position)
{
    if (position < 0 || static_cast<std::size_t>(position) >= queue_.size())
        return;

    invalidate_prefetch();
    const auto index = static_cast<std::size_t>(position);
    const Track track = queue_[index];
    queue_.erase(queue_.begin() + index);
    if (manual_count_ > 0 && static_cast<std::size_t>(manual_count_) > index)
        --manual_count_;
    else
        remove_context_track(track.id);
    remove_queue_rows(index, 1);
}

void PlayerController::queue_clear()
{
    if (queue_.empty())
        return;

    invalidate_prefetch();
    queue_.clear();
    manual_count_ = 0;
    context_full_.clear();
    preceding_.clear();
    queue_model_->clear();
    update_queue_runtime();
}

void PlayerController::toggle_shuffle()
{
    shuffled_ = !shuffled_;
    window_->global<Player>().set_is_shuffled(shuffled_);

    if (static_cast<std::size_t>(manual_count_) < queue_.size()) {
        invalidate_prefetch();
        const auto region_begin = queue_.begin() + manual_count_;
        if (shuffled_) {
            std::shuffle(region_begin, queue_.end(), random_);
        } else {
            std::unordered_map<int, std::size_t> order;
            order.reserve(context_full_.size());
            for (std::size_t i = 0; i < context_full_.size(); ++i)
                order.emplace(context_full_[i].id, i);
            const std::size_t unknown = context_full_.size();
            std::stable_sort(region_begin, queue_.end(),
                             [&order, unknown](const Track &a, const Track &b)
                             {
                                 const auto ia = order.find(a.id);
                                 const auto ib = order.find(b.id);
                                 const std::size_t position_a =
                                     ia != order.end() ? ia->second : unknown;
                                 const std::size_t position_b =
                                     ib != order.end() ? ib->second : unknown;
                                 return position_a < position_b;
                             });
        }
    }
    rebuild_queue_model();
}

void PlayerController::rebuild_queue_model()
{
    std::vector<Song> rows;
    rows.reserve(queue_.size());
    for (const Track &track : queue_)
        rows.push_back(queue_song(covers_, track));
    queue_model_->set_vector(std::move(rows));
    update_queue_runtime();
}

void PlayerController::insert_queue_rows(std::size_t index, std::size_t count)
{
    for (std::size_t offset = 0; offset < count; ++offset)
        queue_model_->insert(index + offset, queue_song(covers_, queue_[index + offset]));
    const std::size_t hydrate = std::min(count, k_queue_cover_hydrate_limit);
    for (std::size_t offset = 0; offset < hydrate; ++offset) {
        const std::size_t row = index + offset;
        request_cover(queue_model_, queue_[row], row);
    }
    update_queue_runtime();
}

void PlayerController::remove_queue_rows(std::size_t index, std::size_t count)
{
    for (std::size_t offset = 0; offset < count; ++offset)
        queue_model_->erase(index);
    update_queue_runtime();
}

void PlayerController::update_queue_runtime()
{
    const std::uint64_t runtime =
        std::accumulate(queue_.begin(), queue_.end(), std::uint64_t{0},
                        [](std::uint64_t sum, const Track &track)
                        { return sum + static_cast<std::uint64_t>(std::max(track.duration, 0)); });
    window_->global<Player>().set_queue_runtime_seconds(static_cast<int>(runtime));
}

void PlayerController::request_cover(std::shared_ptr<slint::VectorModel<Song>> model,
                                     const Track &track, std::size_t index)
{
    const std::string url{track.cover_url};
    if (url.empty())
        return;

    const auto song = model->row_data(index);
    if (!song || song->cover.size().width != 0)
        return;

    const int track_id = track.id;
    covers_.when_ready(url,
                       [model = std::move(model), index, track_id](slint::Image image)
                       {
                           auto row = model->row_data(index);
                           if (!row || row->track.id != track_id
                               || row->cover.size().width != 0)
                               return;
                           row->cover = image;
                           model->set_row_data(index, *row);
                       });
}

void PlayerController::hydrate_queue_covers()
{
    // ponytail: 200 rows per open, cursor rotates; per-visible hydration needs ListView.
    if (!queue_.empty()) {
        const std::size_t start = queue_cover_cursor_ % queue_.size();
        const std::size_t count = std::min(k_queue_cover_hydrate_limit, queue_.size() - start);
        for (std::size_t offset = 0; offset < count; ++offset) {
            const std::size_t index = start + offset;
            request_cover(queue_model_, queue_[index], index);
        }
        queue_cover_cursor_ = (start + count) % queue_.size();
    }

    for (std::size_t index = 0; index < history_.size(); ++index)
        request_cover(history_model_, history_[index], index);
}

void PlayerController::sync_history_model()
{
    std::vector<Song> rows;
    rows.reserve(history_.size());
    for (const Track &track : history_)
        rows.push_back(queue_song(covers_, track));
    history_model_->set_vector(std::move(rows));
    if (!history_.empty())
        request_cover(history_model_, history_.back(), history_.size() - 1);
}

void PlayerController::push_history(const Track &track)
{
    if (!history_.empty() && history_.back().id == track.id)
        return;
    history_.push_back(track);
    if (history_.size() > k_history_limit)
        history_.pop_front();
}

void PlayerController::invalidate_prefetch()
{
    if (!prefetched_index_ && !prefetch_in_flight_)
        return;
    prefetched_index_.reset();
    prefetch_in_flight_ = false;
    pending_quality_label_.clear();
    engine_.abandon_next();
}

bool PlayerController::has_current() const
{
    return window_->global<Player>().get_has_track();
}

Track PlayerController::current_track() const
{
    return window_->global<Player>().get_current_track();
}

void PlayerController::resolve(int track_id, tidal::StreamingQuality quality,
                               std::uint64_t generation, bool next)
{
    client_.get_raw(
        tidal::routes::playback_info(std::to_string(track_id), tidal::quality_name(quality)),
        tidal::Params{{"audioquality", std::string{tidal::quality_name(quality)}},
                      {"playbackmode", "STREAM"},
                      {"assetpresentation", "FULL"}},
        [this, generation, track_id, quality, next](std::string body) mutable
        {
            if (generation_ == generation)
                on_playback_info(std::move(body), track_id, std::move(quality), generation, next);
        },
        [this, generation, track_id, quality, next](tidal::Error error) mutable
        {
            fallback_or_stop(track_id, std::move(quality), generation, next, error);
        });
}

void PlayerController::on_playback_info(std::string body, int track_id,
                                        tidal::StreamingQuality quality,
                                        std::uint64_t generation, bool next)
{
    const auto resolved = tidal::parse_playback_info(body);
    if (!resolved) {
        fallback_or_stop(track_id, std::move(quality), generation, next,
                         tidal::Error{0, "parse", "Could not read the track stream"});
        return;
    }

    const std::string label = tidal::format_quality(resolved->bit_depth,
                                                    resolved->sample_rate, resolved->bitrate);
    auto decoder = make_decoder(*resolved);
    if (next) {
        if (!prefetch_in_flight_)
            return;
        pending_quality_label_ = label;
        engine_.load_next(std::move(decoder));
        return;
    }
    playing_generation_ = generation;
    pending_quality_label_.clear();
    window_->global<Player>().set_quality_label(slint::SharedString{label});
    engine_.load(std::move(decoder), true);
}

void PlayerController::fallback_or_stop(int track_id, tidal::StreamingQuality quality,
                                        std::uint64_t generation, bool next,
                                        const tidal::Error &error)
{
    if (generation_ != generation)
        return;

    if (error.status != 401) {
        if (const auto fallback = tidal::next_quality(quality)) {
            resolve(track_id, *fallback, generation, next);
            return;
        }
    }
    if (next) {
        prefetch_in_flight_ = false;
        prefetched_index_.reset();
        return;
    }
    handle_playback_failure(failure_reason(error), error.status != 401);
}

void PlayerController::on_engine_error(std::string message)
{
    if (generation_ != playing_generation_)
        return;

    const bool fatal = engine_.state() == audio::AudioEngine::State::stopped
                       || engine_.duration_ms() == 0;
    if (!fatal) {
        window_->global<Player>().set_error(slint::SharedString{message});
        return;
    }
    handle_playback_failure(std::move(message), true);
}

void PlayerController::handle_playback_failure(std::string reason, bool skip)
{
    if (skip && ++consecutive_failures_ >= k_max_consecutive_failures) {
        reason = std::to_string(k_max_consecutive_failures) + " tracks in a row failed to play";
        skip = false;
    }

    bool advance = skip;
    if (advance) {
        if (queue_.empty() && repeat_mode_ == RepeatMode::All && !context_full_.empty())
            refill_context();
        advance = !queue_.empty();
    }

    const std::string message =
        "Couldn't play " + title_line(current_track()) + " — " + reason;
    if (!advance) {
        engine_.stop();
        auto &player = window_->global<Player>();
        player.set_is_playing(false);
        player.set_progress(0);
        player.set_quality_label(slint::SharedString{});
        player.set_error(slint::SharedString{message});
    }
    window_->global<Notifier>().invoke_show(slint::SharedString{message});

    if (advance)
        begin_track_from_queue_front();
}

void PlayerController::apply_track(const Track &track, std::uint64_t generation)
{
    if (track_sink_)
        track_sink_(track.id);

    auto &player = window_->global<Player>();
    player.set_current_track(track);
    player.set_title_line(slint::SharedString{title_line(track)});
    player.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::track, std::to_string(track.id)));
    player.set_error(slint::SharedString{});
    player.set_progress(0);
    pending_quality_label_.clear();

    const std::string url{track.cover_url};
    if (url.empty()) {
        player.set_cover(slint::Image());
        return;
    }

    player.set_cover(covers_.get(url));
    covers_.when_ready(url,
                       [this, generation](slint::Image image)
                       {
                           if (generation_ == generation)
                               window_->global<Player>().set_cover(image);
                       });
}

void PlayerController::on_finished()
{
    if (repeat_mode_ == RepeatMode::One) {
        engine_.seek_ms(0);
        engine_.play();
        return;
    }
    if (queue_.empty() && repeat_mode_ == RepeatMode::All && !context_full_.empty())
        refill_context();
    if (queue_.empty()) {
        window_->global<Player>().set_is_playing(false);
        return;
    }
    begin_track_from_queue_front();
}

void PlayerController::on_advanced()
{
    if (!prefetched_index_ || queue_.empty())
        return;

    ++generation_;
    playing_generation_ = generation_;
    prefetched_index_.reset();
    prefetch_in_flight_ = false;

    const Track track = queue_.front();
    queue_.erase(queue_.begin());
    if (manual_count_ > 0)
        --manual_count_;
    remove_queue_rows(0, 1);
    if (has_current())
        push_history(current_track());
    apply_track(track, generation_);
    if (!pending_quality_label_.empty())
        window_->global<Player>().set_quality_label(
            slint::SharedString{std::exchange(pending_quality_label_, {})});
    sync_history_model();
}

std::optional<std::size_t> PlayerController::next_index() const
{
    if (queue_.empty() || repeat_mode_ == RepeatMode::One)
        return std::nullopt;
    return std::size_t{0};
}

void PlayerController::tick()
{
    auto &player = window_->global<Player>();
    if (engine_.state() == audio::AudioEngine::State::playing
        && generation_ == playing_generation_)
        consecutive_failures_ = 0;
    const std::uint64_t duration = engine_.duration_ms();
    const std::uint64_t position = engine_.position_ms();
    player.set_progress(duration > 0
                            ? std::clamp(static_cast<float>(position)
                                             / static_cast<float>(duration),
                                         0.0f, 1.0f)
                            : 0.0f);
    player.set_is_playing(engine_.state() == audio::AudioEngine::State::playing);

    if (position_sink_)
        position_sink_(static_cast<std::int64_t>(position));

    if (prefetch_in_flight_ || prefetched_index_ || duration == 0
        || engine_.state() != audio::AudioEngine::State::playing)
        return;
    if (position >= duration || duration - position > k_prefetch_remaining_ms)
        return;

    const auto next = next_index();
    if (!next)
        return;
    prefetched_index_ = *next;
    prefetch_in_flight_ = true;
    resolve(queue_[*next].id, settings_.get().streaming_quality, generation_, true);
}

void PlayerController::set_position_sink(std::function<void(std::int64_t)> sink)
{
    position_sink_ = std::move(sink);
}

void PlayerController::set_track_sink(std::function<void(int)> sink)
{
    track_sink_ = std::move(sink);
}

void PlayerController::set_track_favorite(int track_id, bool favorite)
{
    if (window_->global<Player>().get_current_track().id == track_id)
        window_->global<Player>().set_is_favorite(favorite);
}

void PlayerController::apply_quality_change()
{
    invalidate_prefetch();
}

void PlayerController::sign_out_reset()
{
    ++generation_;
    engine_.stop();
    history_.clear();
    sync_history_model();
    queue_clear();

    auto &player = window_->global<Player>();
    player.set_current_track(Track{});
    player.set_title_line(slint::SharedString{});
    player.set_cover(slint::Image());
    player.set_is_playing(false);
    player.set_is_favorite(false);
    player.set_progress(0);
    player.set_error(slint::SharedString{});
}

void PlayerController::refresh_favorite()
{
    const Track current = window_->global<Player>().get_current_track();
    if (current.id != 0)
        set_track_favorite(current.id, favorites_.is_favorite(tidal::fav_kind::track,
                                                              std::to_string(current.id)));
}

} // namespace slidal
