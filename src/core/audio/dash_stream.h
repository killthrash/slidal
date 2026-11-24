#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace slidal::audio
{

class DashStream
{
  public:
    explicit DashStream(std::vector<std::string> segments);
    ~DashStream();

    void stop();

    [[nodiscard]] std::size_t segment_count() const { return segments_.size(); }
    [[nodiscard]] bool failed() const;
    [[nodiscard]] std::string error() const;
    [[nodiscard]] std::uint64_t complete_end() const;
    [[nodiscard]] bool fetch_done() const;

    bool wait_for_complete_segments(std::size_t count, std::chrono::milliseconds timeout);
    std::size_t read_at(std::uint64_t offset, unsigned char *destination, std::size_t bytes);

  private:
    struct SegmentRecord {
        std::size_t index;
        std::uint64_t start;
        std::uint64_t end;
    };

    void run();
    void evict_behind(std::uint64_t frontier);
    std::size_t serve_evicted(std::uint64_t offset, unsigned char *destination,
                              std::size_t bytes);

    std::vector<std::string> segments_;
    std::vector<std::size_t> pending_;
    std::size_t next_index_{0};
    std::uint64_t reset_generation_{0};

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<unsigned char> buffer_;
    std::uint64_t window_start_{0};
    std::vector<SegmentRecord> records_;
    std::size_t record_front_{0};
    std::uint64_t read_frontier_{0};
    std::size_t cached_segment_index_{0};
    std::uint64_t cached_segment_generation_{0};
    std::uint64_t cached_segment_start_{0};
    std::uint64_t cached_segment_end_{0};
    std::vector<unsigned char> cached_segment_data_;
    bool fetch_done_{false};
    std::string error_;
    bool stopped_{false};

    std::thread thread_;
};

} // namespace slidal::audio
