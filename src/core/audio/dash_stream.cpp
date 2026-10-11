#include "dash_stream.h"

#include <cpr/async.h>
#include <cpr/cpr.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <utility>

namespace slidal::audio {

namespace {

constexpr std::size_t k_chunk_request_timeout_ms = 10000;
constexpr std::size_t k_connect_timeout_ms = 15000;
constexpr std::size_t k_window_bytes = 8ull * 1024 * 1024;
constexpr std::uint64_t k_retain_bytes = 1024 * 1024;
constexpr int k_max_fetch_attempts = 5;
constexpr int k_max_fetch_rounds = 2;
constexpr std::size_t k_parallel_fetch = 6;

std::mutex session_pool_mutex;
std::vector<std::unique_ptr<cpr::Session>> session_pool;

std::unique_ptr<cpr::Session> make_session()
{
    auto session = std::make_unique<cpr::Session>();
    session->SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::disabled}});
    session->SetHeader(
        cpr::Header{{"User-Agent", std::string{"TIDAL_NATIVE_PLAYER/WIN/3.1.4.221"}}});
    session->SetTimeout(cpr::Timeout{k_chunk_request_timeout_ms});
    session->SetConnectTimeout(cpr::ConnectTimeout{k_connect_timeout_ms});
    return session;
}

std::unique_ptr<cpr::Session> acquire_session()
{
    {
        std::lock_guard lock(session_pool_mutex);
        if (!session_pool.empty()) {
            auto session = std::move(session_pool.back());
            session_pool.pop_back();
            return session;
        }
    }
    return make_session();
}

void recycle_session(std::unique_ptr<cpr::Session> session)
{
    std::lock_guard lock(session_pool_mutex);
    if (session_pool.size() < 16)
        session_pool.push_back(std::move(session));
}

cpr::AsyncResponse launch_fetch(const std::string &url)
{
    return cpr::async([url]
    {
        std::unique_ptr<cpr::Session> session = acquire_session();
        session->SetUrl(cpr::Url{url});
        cpr::Response response = session->Get();
        recycle_session(std::move(session));
        return response;
    });
}

cpr::Response fetch_with_retry(const std::string &url)
{
    std::unique_ptr<cpr::Session> session = acquire_session();
    cpr::Response response;
    for (int attempt = 0; attempt < k_max_fetch_attempts; ++attempt) {
        session->SetUrl(cpr::Url{url});
        response = session->Get();
        const bool ok = response.error.code == cpr::ErrorCode::OK
                        && (response.status_code == 200 || response.status_code == 206);
        const bool retryable = response.error.code != cpr::ErrorCode::OK
                               || response.status_code >= 500 || response.status_code == 429;
        if (ok || !retryable)
            break;
        if (attempt + 1 < k_max_fetch_attempts)
            session = make_session();
        std::this_thread::sleep_for(std::chrono::milliseconds(250 * (attempt + 1)));
    }
    recycle_session(std::move(session));
    return response;
}

} // namespace

DashStream::DashStream(std::vector<std::string> segments)
    : segments_(segments), pending_(segments.size()), thread_([this] { run(); })
{
    for (std::size_t index = 0; index < segments_.size(); ++index)
        pending_[index] = index;
}

DashStream::~DashStream()
{
    stop();
    if (thread_.joinable())
        thread_.join();
}

void DashStream::stop()
{
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    cv_.notify_all();
}

bool DashStream::failed() const
{
    std::lock_guard lock(mutex_);
    return !error_.empty();
}

std::string DashStream::error() const
{
    std::lock_guard lock(mutex_);
    return error_;
}

std::uint64_t DashStream::complete_end() const
{
    std::lock_guard lock(mutex_);
    return records_.empty() ? 0 : records_.back().end;
}

bool DashStream::fetch_done() const
{
    std::lock_guard lock(mutex_);
    return fetch_done_;
}

bool DashStream::wait_for_complete_segments(std::size_t count, std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    const bool reached = cv_.wait_for(lock, timeout, [&]
    {
        if (records_.size() < count && window_start_ + buffer_.size() > read_frontier_) {
            read_frontier_ = window_start_ + buffer_.size() - 1;
            cv_.notify_all();
        }
        return stopped_ || !error_.empty() || records_.size() >= count;
    });
    return reached && error_.empty() && records_.size() >= count;
}

std::size_t DashStream::serve_evicted(std::uint64_t offset, unsigned char *destination,
                                      std::size_t bytes)
{
    std::size_t record_index = 0;
    std::uint64_t record_start = 0;
    std::uint64_t record_end = 0;
    std::uint64_t generation = 0;
    bool have_cache = false;
    {
        std::lock_guard lock(mutex_);
        for (std::size_t position = record_front_; position < records_.size(); ++position) {
            const SegmentRecord &candidate = records_[position];
            if (candidate.start <= offset && offset < candidate.end) {
                record_index = candidate.index;
                record_start = candidate.start;
                record_end = candidate.end;
                break;
            }
        }
        if (record_end == 0 || record_index >= segments_.size())
            return 0;
        generation = reset_generation_;
        have_cache = cached_segment_index_ == record_index
                     && cached_segment_generation_ == generation;
    }

    if (!have_cache) {
        const cpr::Response response = fetch_with_retry(segments_[record_index]);
        std::lock_guard lock(mutex_);
        if (stopped_ || generation != reset_generation_
            || response.error.code != cpr::ErrorCode::OK
            || (response.status_code != 200 && response.status_code != 206))
            return 0;
        cached_segment_index_ = record_index;
        cached_segment_generation_ = generation;
        cached_segment_data_.assign(response.text.begin(), response.text.end());
        cached_segment_start_ = record_start;
        cached_segment_end_ = record_end;
    }

    std::lock_guard lock(mutex_);
    if (stopped_ || generation != reset_generation_)
        return 0;
    if (offset < cached_segment_start_ || offset >= cached_segment_end_)
        return 0;
    const std::size_t in_segment = static_cast<std::size_t>(offset - cached_segment_start_);
    if (in_segment >= cached_segment_data_.size())
        return 0;
    const std::size_t available =
        std::min<std::size_t>(bytes, cached_segment_data_.size() - in_segment);
    std::memcpy(destination, cached_segment_data_.data() + in_segment, available);
    return available;
}

std::size_t DashStream::read_at(std::uint64_t offset, unsigned char *destination,
                                std::size_t bytes)
{
    std::unique_lock lock(mutex_);
    for (;;) {
        if (offset >= window_start_ && offset < window_start_ + buffer_.size()) {
            const std::size_t relative = static_cast<std::size_t>(offset - window_start_);
            const std::size_t available =
                std::min<std::size_t>(bytes, buffer_.size() - relative);
            std::memcpy(destination, buffer_.data() + relative, available);
            read_frontier_ = std::max(read_frontier_, offset + available);
            cv_.notify_all();
            return available;
        }
        if (stopped_)
            return 0;
        if (offset < window_start_) {
            lock.unlock();
            const std::size_t served = serve_evicted(offset, destination, bytes);
            lock.lock();
            return served;
        }
        if (fetch_done_ || !error_.empty())
            return 0;
        read_frontier_ = std::max(read_frontier_, offset);
        cv_.wait(lock);
    }
}

void DashStream::evict_behind(std::uint64_t frontier)
{
    const std::uint64_t keep_from = frontier > k_retain_bytes ? frontier - k_retain_bytes : 0;
    while (record_front_ < records_.size() && buffer_.size() > k_window_bytes) {
        const std::uint64_t first_end = records_[record_front_].end;
        if (first_end > keep_from)
            break;
        const std::size_t drop = static_cast<std::size_t>(first_end - window_start_);
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<long>(drop));
        window_start_ = first_end;
        ++record_front_;
    }
}

void DashStream::run()
{
    struct Inflight {
        std::size_t segment_index;
        std::uint64_t generation;
        cpr::AsyncResponse response;
    };
    std::deque<Inflight> inflight;
    std::size_t next_launch = 0;
    int front_retries = 0;

    for (;;) {
        {
            std::unique_lock lock(mutex_);
            for (;;) {
                if (stopped_)
                    return;
                const std::uint64_t fetch_end = window_start_ + buffer_.size();
                const bool lookahead_full =
                    read_frontier_ + static_cast<std::uint64_t>(k_window_bytes)
                    <= fetch_end;
                while (next_launch < pending_.size() && error_.empty() && !lookahead_full
                       && inflight.size() < k_parallel_fetch) {
                    const std::size_t position = next_launch++;
                    const std::size_t index = pending_[position];
                    inflight.push_back(
                        {index, reset_generation_, launch_fetch(segments_[index])});
                }
                if (!inflight.empty())
                    break;
                const bool done = error_.empty() && next_launch >= pending_.size();
                if (done != fetch_done_) {
                    fetch_done_ = done;
                    cv_.notify_all();
                }
                cv_.wait(lock);
            }
        }

        auto &future = inflight.front().response;
        while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
            std::lock_guard lock(mutex_);
            if (stopped_)
                return;
        }
        cpr::Response response = future.get();

        std::size_t segment_index = 0;
        std::uint64_t generation = 0;
        {
            std::lock_guard lock(mutex_);
            segment_index = inflight.front().segment_index;
            generation = inflight.front().generation;
            inflight.pop_front();
            if (stopped_)
                return;
            if (generation != reset_generation_ || !error_.empty())
                continue;
            const bool ok = response.error.code == cpr::ErrorCode::OK
                            && (response.status_code == 200 || response.status_code == 206);
            if (!ok) {
                const bool retryable = response.error.code != cpr::ErrorCode::OK
                                       || response.status_code >= 500
                                       || response.status_code == 429;
                if (retryable && front_retries < k_max_fetch_rounds) {
                    ++front_retries;
                    inflight.push_front({segment_index, generation,
                                         launch_fetch(segments_[segment_index])});
                    cv_.notify_all();
                    continue;
                }
                error_ = "segment fetch failed: " + segments_[segment_index];
                cv_.notify_all();
                continue;
            }
            front_retries = 0;
            ++next_index_;
            const std::uint64_t start = window_start_ + buffer_.size();
            buffer_.insert(buffer_.end(), response.text.begin(), response.text.end());
            records_.push_back({segment_index, start, window_start_ + buffer_.size()});
            evict_behind(read_frontier_);
            cv_.notify_all();
        }
    }
}

} // namespace slidal::audio
