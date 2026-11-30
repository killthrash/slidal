#include "playback_reporter.h"

#include "auth.h"
#include "config.h"
#include "core/app_paths.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <utility>

namespace slidal::last_fm
{

PlaybackReporter::PlaybackReporter(std::function<void()> on_session_invalid)
    : on_session_invalid_(std::move(on_session_invalid)),
      queue_path_(settings_file().parent_path() / config::queue_filename)
{
    restore();
    worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

void PlaybackReporter::begin(TrackMetadata track, std::uint64_t output_ns)
{
    track_ = std::move(track);
    baseline_ns_ = output_ns;
    timestamp_.clear();
}

void PlaybackReporter::sample(std::uint64_t output_ns)
{
    if (!track_ || !timestamp_.empty() || output_ns <= baseline_ns_)
        return;

    const auto started = std::chrono::system_clock::now() -
                         std::chrono::nanoseconds(output_ns - baseline_ns_);
    timestamp_ = std::to_string(std::chrono::floor<std::chrono::seconds>(started)
                                    .time_since_epoch().count());
    {
        std::lock_guard lock(mutex_);
        now_playing_ = *track_;
    }
    ready_.notify_one();
}

void PlaybackReporter::end(std::uint64_t output_ns)
{
    if (!track_)
        return;

    sample(output_ns);
    const auto half_duration = std::chrono::milliseconds{track_->duration_seconds * std::int64_t{500}};
    const auto threshold = std::min(
        half_duration, std::chrono::milliseconds{config::maximum_scrobble_threshold});
    if (output_ns > baseline_ns_ && track_->duration_seconds > config::minimum_track_seconds &&
        output_ns - baseline_ns_ >=
            static_cast<std::uint64_t>(std::chrono::nanoseconds{threshold}.count())) {
        {
            std::lock_guard lock(mutex_);
            pending_.push_back({std::move(*track_), std::move(timestamp_)});
            dirty_ = !save();
        }
        ready_.notify_one();
    }
    track_.reset();
}

bool PlaybackReporter::disconnect()
{
    {
        std::lock_guard lock(mutex_);
        std::error_code error;
        std::filesystem::remove(queue_path_, error);
        if (error)
            return false;
        if (!unlink_account()) {
            dirty_ = !save();
            ready_.notify_one();
            return false;
        }

        track_.reset();
        now_playing_.reset();
        pending_.clear();
        dirty_ = false;
        ++connection_generation_;
    }
    ready_.notify_one();
    return true;
}

void PlaybackReporter::restore()
{
    std::ifstream input(queue_path_, std::ios::binary);
    Submission submission;
    auto &track = submission.track;
    while (input >> std::quoted(submission.timestamp) >> std::quoted(track.artist)
                 >> std::quoted(track.title) >> std::quoted(track.album)
                 >> track.duration_seconds >> track.track_number)
        pending_.push_back(std::move(submission));
}

bool PlaybackReporter::save() const
{
    std::error_code error;
    std::filesystem::create_directories(queue_path_.parent_path(), error);
    auto temporary = queue_path_;
    temporary += ".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    for (const auto &[track, timestamp] : pending_)
        output << std::quoted(timestamp) << ' ' << std::quoted(track.artist) << ' '
               << std::quoted(track.title) << ' ' << std::quoted(track.album) << ' '
               << track.duration_seconds << ' ' << track.track_number << '\n';
    output.close();
    if (output) {
        std::filesystem::rename(temporary, queue_path_, error);
        if (!error)
            return true;
    }
    return false;
}

void PlaybackReporter::run(std::stop_token stop)
{
    using Clock = std::chrono::steady_clock;
    auto next_attempt = Clock::time_point::min();
    std::uint64_t generation = 0;
    while (!stop.stop_requested()) {
        Submission submission;
        std::string session;
        {
            std::unique_lock lock(mutex_);
            const auto deadline = pending_.empty() && !dirty_ ? Clock::time_point::max() : next_attempt;
            ready_.wait_until(lock, stop, deadline, [this, &next_attempt, &generation] {
                return generation != connection_generation_ || now_playing_.has_value() ||
                       ((!pending_.empty() || dirty_) && Clock::now() >= next_attempt);
            });
            if (stop.stop_requested())
                return;
            if (generation != connection_generation_) {
                generation = connection_generation_;
                next_attempt = Clock::time_point::min();
            }
            if (Clock::now() >= next_attempt && dirty_) {
                dirty_ = !save();
                if (dirty_)
                    next_attempt = Clock::now() + config::retry_delay;
            }
            if (!pending_.empty() && Clock::now() >= next_attempt) {
                submission = pending_.front();
            } else if (now_playing_) {
                submission.track = std::move(*now_playing_);
                now_playing_.reset();
            } else {
                continue;
            }
            session = playback_session();
        }

        const auto result = report_playback(submission.track, submission.timestamp, session);
        std::lock_guard lock(mutex_);
        if (generation != connection_generation_)
            continue;
        if (result == ReportResult::session_invalid)
            on_session_invalid_();
        if (submission.timestamp.empty())
            continue;

        if (result == ReportResult::delivered || result == ReportResult::rejected) {
            pending_.pop_front();
            dirty_ = !save();
        }
        next_attempt = dirty_ || result == ReportResult::retry ||
                       result == ReportResult::session_invalid || result == ReportResult::no_session
                           ? Clock::now() + config::retry_delay
                           : Clock::time_point::min();
    }
}

}
