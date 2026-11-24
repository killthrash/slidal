#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace slidal::media
{

enum class PlaybackStatus { stopped,
                            paused,
                            playing };

struct MediaMetadata {
    std::string title;
    std::string artist;
    std::string album;
    std::vector<std::byte> thumbnail;
    std::uint64_t duration_ms{0};
    std::uint64_t track_token{0};
    std::string art_url;
};

// Invoked on OS media-system threads (never the calling thread).
// The owner must marshal to its own thread before touching UI state.
struct MediaControlsSink {
    std::function<void()> play;
    std::function<void()> pause;
    std::function<void()> toggle;
    std::function<void()> next;
    std::function<void()> previous;
    std::function<void(std::int64_t, std::uint64_t)> seek_ms;
    std::function<void()> stop;
    std::function<void(double)> volume;
};

class MediaControls
{
  public:
    static std::unique_ptr<MediaControls> create(void *native_window, const MediaControlsSink &sink);

    virtual ~MediaControls() = default;
    virtual void set_metadata(const MediaMetadata &metadata) = 0;
    virtual void set_status(PlaybackStatus status) = 0;
    virtual void set_position(std::uint64_t position_ms, std::uint64_t duration_ms) = 0;
    virtual void notify_seek(std::uint64_t) {}
    virtual void set_navigation(bool, bool) {}
    virtual void set_volume(double) {}
};

} // namespace slidal::media
