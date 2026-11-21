#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace slidal::audio
{

class HttpStream
{
  public:
    HttpStream(std::string url, std::array<unsigned char, 16> key, std::array<unsigned char, 16> iv,
               bool encrypted);
    ~HttpStream();

    void stop();

    [[nodiscard]] std::uint64_t total_size() const
    {
        std::lock_guard lock(mutex_);
        return total_size_;
    }
    [[nodiscard]] std::uint64_t fetched_bytes() const;
    [[nodiscard]] bool failed() const;
    [[nodiscard]] std::string error() const;

    std::size_t read_at(std::uint64_t offset, unsigned char *destination, std::size_t bytes);
    void reposition(std::uint64_t offset);

  private:
    struct Decryptor;

    void run();
    void ensure_window(std::uint64_t offset);
    void evict_behind();
    bool decrypt_chunk(std::uint64_t offset, const unsigned char *cipher, std::size_t bytes);

    std::string url_;
    std::array<unsigned char, 16> iv_;
    bool encrypted_;
    std::unique_ptr<Decryptor> decryptor_;
    std::vector<unsigned char> plain_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<unsigned char> buffer_;
    std::uint64_t buffer_begin_{0};
    std::uint64_t next_fetch_{0};
    std::uint64_t total_size_{0};
    std::uint64_t read_frontier_{0};
    bool fetch_done_{false};
    std::string error_;
    bool stopped_{false};
    std::atomic<bool> abort_{false};

    std::thread thread_;
};

} // namespace slidal::audio
