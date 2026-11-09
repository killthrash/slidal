#include "stream_source.h"

#include <psa/crypto.h>

#include <cpr/cpr.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <string_view>

namespace slidal::audio {

using namespace std::chrono_literals;

namespace {

constexpr std::uint64_t k_chunk_bytes = 1024 * 1024;
// ponytail: fixed 8 MiB look-ahead; raise if long-range scrubs feel network-bound.
constexpr std::uint64_t k_read_ahead_bytes = 8ull * 1024 * 1024;
constexpr std::uint64_t k_retain_bytes = 1024 * 1024;
constexpr int k_max_fetch_attempts = 3;
constexpr auto k_read_wait = 500ms;
constexpr std::string_view k_range_user_agent = "TIDAL_NATIVE_PLAYER/WIN/3.1.4.221";

void advance_counter(std::array<unsigned char, 16> &counter, std::uint64_t blocks)
{
    unsigned carry = 0;
    std::uint64_t add = blocks;
    for (int index = 15; index >= 0 && (add != 0 || carry != 0); --index) {
        const unsigned sum = counter[index] + static_cast<unsigned>(add & 0xFF) + carry;
        counter[index] = static_cast<unsigned char>(sum & 0xFF);
        carry = sum >> 8;
        add >>= 8;
    }
}

std::uint64_t total_from_content_range(const std::string &value)
{
    const std::size_t slash = value.rfind('/');
    if (slash == std::string::npos)
        return 0;
    const std::string_view tail = std::string_view{value}.substr(slash + 1);
    if (tail == "*")
        return 0;
    std::uint64_t total = 0;
    const auto result = std::from_chars(tail.data(), tail.data() + tail.size(), total);
    if (result.ec != std::errc{} || result.ptr != tail.data() + tail.size())
        return 0;
    return total;
}

} // namespace

struct HttpStream::Decryptor
{
    explicit Decryptor(const std::array<unsigned char, 16> &key)
    {
        if (psa_crypto_init() != PSA_SUCCESS)
            return;
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_DECRYPT);
        psa_set_key_algorithm(&attributes, PSA_ALG_CTR);
        psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
        psa_set_key_bits(&attributes, 128);
        if (psa_import_key(&attributes, key.data(), key.size(), &key_id_) == PSA_SUCCESS)
            ready_ = true;
    }

    ~Decryptor()
    {
        if (ready_)
            psa_destroy_key(key_id_);
    }

    Decryptor(const Decryptor &) = delete;
    Decryptor &operator=(const Decryptor &) = delete;

    bool decrypt(std::uint64_t offset, const unsigned char *cipher, std::size_t bytes,
                 const std::array<unsigned char, 16> &iv,
                 std::vector<unsigned char> &plain) const
    {
        if (!ready_)
            return false;

        std::array<unsigned char, 16> counter = iv;
        advance_counter(counter, offset / 16);

        plain.resize(bytes);
        psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
        std::size_t written = 0;
        if (psa_cipher_decrypt_setup(&operation, key_id_, PSA_ALG_CTR) != PSA_SUCCESS
            || psa_cipher_set_iv(&operation, counter.data(), counter.size()) != PSA_SUCCESS
            || psa_cipher_update(&operation, cipher, bytes, plain.data(), plain.size(), &written)
                   != PSA_SUCCESS) {
            psa_cipher_abort(&operation);
            plain.clear();
            return false;
        }
        psa_cipher_abort(&operation);
        plain.resize(written);
        return true;
    }

private:
    mbedtls_svc_key_id_t key_id_{};
    bool ready_{false};
};

HttpStream::HttpStream(std::string url, std::array<unsigned char, 16> key,
                       std::array<unsigned char, 16> iv, bool encrypted)
    : url_(std::move(url)), iv_(iv), encrypted_(encrypted)
{
    if (encrypted_)
        decryptor_ = std::make_unique<Decryptor>(key);
    thread_ = std::thread([this] { run(); });
}

HttpStream::~HttpStream()
{
    stop();
    if (thread_.joinable())
        thread_.join();
}

void HttpStream::stop()
{
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    abort_.store(true, std::memory_order_relaxed);
    cv_.notify_all();
}

std::uint64_t HttpStream::fetched_bytes() const
{
    std::lock_guard lock(mutex_);
    return next_fetch_;
}

bool HttpStream::failed() const
{
    std::lock_guard lock(mutex_);
    return !error_.empty();
}

std::string HttpStream::error() const
{
    std::lock_guard lock(mutex_);
    return error_;
}

void HttpStream::ensure_window(std::uint64_t offset)
{
    const std::uint64_t window_end = buffer_begin_ + buffer_.size();
    if (offset >= buffer_begin_ && offset < window_end)
        return;

    const std::uint64_t aligned = encrypted_ ? offset / 16 * 16 : offset;
    buffer_begin_ = aligned;
    read_frontier_ = aligned;
    buffer_.clear();
    next_fetch_ = aligned;
    fetch_done_ = false;
    cv_.notify_all();
}

std::size_t HttpStream::read_at(std::uint64_t offset, unsigned char *destination, std::size_t bytes)
{
    if (bytes == 0)
        return 0;

    std::unique_lock lock(mutex_);
    const auto covered = [&](std::uint64_t position, std::size_t count)
    {
        return position >= buffer_begin_ && position + count <= buffer_begin_ + buffer_.size();
    };

    for (;;) {
        if (total_size_ > 0 && offset >= total_size_)
            return 0;
        if (covered(offset, bytes))
            break;

        const std::uint64_t available_end = buffer_begin_ + buffer_.size();
        const bool exhausted = fetch_done_ || stopped_ || !error_.empty();
        if (exhausted && offset >= available_end)
            return 0;
        if (exhausted) {
            if (offset < buffer_begin_)
                return 0;
            bytes = static_cast<std::size_t>(available_end - offset);
            break;
        }

        ensure_window(offset);
        read_frontier_ = std::max(read_frontier_, offset);
        cv_.notify_all();
        cv_.wait_for(lock, k_read_wait);
    }

    const std::size_t start = static_cast<std::size_t>(offset - buffer_begin_);
    const std::size_t count = std::min(bytes, buffer_.size() - start);
    std::memcpy(destination, buffer_.data() + start, count);
    read_frontier_ = std::max(read_frontier_, offset + count);
    return count;
}

void HttpStream::reposition(std::uint64_t offset)
{
    std::lock_guard lock(mutex_);
    ensure_window(offset);
}

void HttpStream::evict_behind()
{
    const std::uint64_t keep_from =
        read_frontier_ > k_retain_bytes ? read_frontier_ - k_retain_bytes : 0;
    if (keep_from <= buffer_begin_)
        return;
    const std::size_t drop = static_cast<std::size_t>(
        std::min<std::uint64_t>(keep_from - buffer_begin_, buffer_.size()));
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(drop));
    buffer_begin_ += drop;
}

bool HttpStream::decrypt_chunk(std::uint64_t offset, const unsigned char *cipher,
                               std::size_t bytes)
{
    if (!encrypted_) {
        plain_.assign(cipher, cipher + bytes);
        return true;
    }
    return decryptor_ && decryptor_->decrypt(offset, cipher, bytes, iv_, plain_);
}

void HttpStream::run()
{
    cpr::Session session;
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::disabled}});
    session.SetHeader(cpr::Header{{"User-Agent", std::string{k_range_user_agent}}});
    session.SetUrl(cpr::Url{url_});
    session.SetTimeout(cpr::Timeout{20000});
    session.SetConnectTimeout(cpr::ConnectTimeout{15000});
    session.SetProgressCallback(cpr::ProgressCallback{
        [this](cpr::cpr_pf_arg_t, cpr::cpr_pf_arg_t, cpr::cpr_pf_arg_t, cpr::cpr_pf_arg_t,
               intptr_t)
        { return !abort_.load(std::memory_order_relaxed); }});

    const auto can_fetch = [this]
    {
        return !fetch_done_ && (total_size_ == 0 || next_fetch_ < total_size_)
               && next_fetch_ <= read_frontier_ + k_read_ahead_bytes;
    };

    for (;;) {
        std::uint64_t start = 0;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&]
                     { return stopped_ || !error_.empty() || can_fetch(); });
            if (stopped_ || !error_.empty())
                return;
            start = next_fetch_;
        }

        std::uint64_t end = start + k_chunk_bytes;
        if (total_size_ > 0 && end > total_size_)
            end = total_size_;

        cpr::Response response;
        for (int attempt = 0; attempt < k_max_fetch_attempts; ++attempt) {
            if (abort_.load(std::memory_order_relaxed))
                break;
            session.SetHeader(cpr::Header{
                {"User-Agent", std::string{k_range_user_agent}},
                {"Range", "bytes=" + std::to_string(start) + "-" + std::to_string(end - 1)}});
            response = session.Get();
            if (response.error.code == cpr::ErrorCode::OK)
                break;
            if (attempt + 1 < k_max_fetch_attempts
                && !abort_.load(std::memory_order_relaxed))
                std::this_thread::sleep_for(std::chrono::milliseconds(250 * (attempt + 1)));
        }

        {
            std::lock_guard lock(mutex_);
            if (stopped_)
                return;
        }

        if (response.error.code != cpr::ErrorCode::OK) {
            std::lock_guard lock(mutex_);
            error_ = response.error.message;
            cv_.notify_all();
            return;
        }

        if (response.status_code == 416) {
            std::lock_guard lock(mutex_);
            fetch_done_ = true;
            cv_.notify_all();
            continue;
        }

        if (response.status_code != 206 && response.status_code != 200) {
            std::lock_guard lock(mutex_);
            error_ = "Stream request failed (HTTP " + std::to_string(response.status_code) + ")";
            cv_.notify_all();
            return;
        }

        if (response.status_code == 200 && start != 0) {
            std::lock_guard lock(mutex_);
            error_ = "Range requests unsupported";
            cv_.notify_all();
            return;
        }

        if (response.text.empty()) {
            std::lock_guard lock(mutex_);
            fetch_done_ = true;
            cv_.notify_all();
            continue;
        }

        const auto *cipher = reinterpret_cast<const unsigned char *>(response.text.data());
        if (!decrypt_chunk(start, cipher, response.text.size())) {
            std::lock_guard lock(mutex_);
            error_ = "Stream decryption failed";
            cv_.notify_all();
            return;
        }

        std::lock_guard lock(mutex_);
        if (stopped_)
            return;
        if (buffer_begin_ + buffer_.size() == start) {
            buffer_.insert(buffer_.end(), plain_.begin(), plain_.end());
            next_fetch_ = start + plain_.size();
        }
        evict_behind();
        if (response.status_code == 206) {
            if (const auto range = response.header.find("Content-Range"); range != response.header.end())
                total_size_ = total_from_content_range(range->second);
        } else {
            total_size_ = next_fetch_;
        }
        if (total_size_ > 0 && next_fetch_ >= total_size_)
            fetch_done_ = true;
        cv_.notify_all();
    }
}

} // namespace slidal::audio
