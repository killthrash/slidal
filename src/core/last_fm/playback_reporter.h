#pragma once

#include "reporting.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace slidal::last_fm
{

class PlaybackReporter
{
  public:
    explicit PlaybackReporter(std::function<void()> on_session_invalid);
    void begin(TrackMetadata track, std::uint64_t output_ns);
    void sample(std::uint64_t output_ns);
    void end(std::uint64_t output_ns);
    bool disconnect();

  private:
    struct Submission {
        TrackMetadata track;
        std::string timestamp;
    };

    void restore();
    bool save() const;
    void run(std::stop_token stop);

    std::optional<TrackMetadata> track_;
    std::uint64_t baseline_ns_{};
    std::string timestamp_;
    std::function<void()> on_session_invalid_;
    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::filesystem::path queue_path_;
    std::deque<Submission> pending_;
    std::optional<TrackMetadata> now_playing_;
    bool dirty_{};
    std::uint64_t connection_generation_{};
    std::jthread worker_;
};

}
