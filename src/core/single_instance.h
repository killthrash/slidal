#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal::single_instance {

inline constexpr std::size_t k_max_message_bytes = 64 * 1024;

// Owning process claims the endpoint and listens; any later process has its
// args forwarded to the primary and can exit. If the endpoint cannot be
// acquired for an unexpected reason (sandbox, permissions), the guard still
// reports primary: a broken guard must never block startup.
class Guard {
public:
    using RemoteArgsHandler = std::function<void(std::vector<std::string>)>;

    Guard(std::vector<std::string> args, RemoteArgsHandler on_remote_args);
    ~Guard();

    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;

    [[nodiscard]] bool is_primary() const { return primary_; }
    // False when args were already forwarded to the running primary instance.
    // on_remote_args is invoked from a background thread; dispatch to the UI
    // thread before touching Slint objects.

private:
    struct Impl;

    std::unique_ptr<Impl> impl_;
    bool primary_{false};
};

// Brings a native top-level window to the front, working around the Windows
// foreground lock. `native_window` is an HWND; must be called on the thread
// that owns the window. No-op without an implementation (non-Windows).
void raise_native_window(void *native_window);

namespace detail {

inline std::uint64_t fnv1a(std::string_view data)
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (const char c : data) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

inline std::string encode_args(const std::vector<std::string> &args)
{
    std::string out;
    out.reserve(4 + args.size() * 8);
    const auto put_u32 = [&out](std::uint32_t value)
    {
        for (int shift = 0; shift < 32; shift += 8)
            out.push_back(static_cast<char>(value >> shift));
    };
    put_u32(static_cast<std::uint32_t>(args.size()));
    for (const std::string &arg : args) {
        put_u32(static_cast<std::uint32_t>(arg.size()));
        out += arg;
    }
    return out;
}

inline std::optional<std::vector<std::string>> decode_args(std::string_view data)
{
    if (data.size() > k_max_message_bytes)
        return std::nullopt;

    std::vector<std::string> args;
    std::size_t pos = 0;
    const auto take_u32 = [&]() -> std::optional<std::uint32_t>
    {
        if (pos + 4 > data.size())
            return std::nullopt;
        std::uint32_t value = 0;
        for (int shift = 0; shift < 32; shift += 8)
            value |= static_cast<std::uint32_t>(static_cast<unsigned char>(data[pos++])) << shift;
        return value;
    };

    const auto count = take_u32();
    if (!count || *count > 4096)
        return std::nullopt;
    args.reserve(*count);
    for (std::uint32_t i = 0; i < *count; ++i) {
        const auto length = take_u32();
        if (!length || pos + *length > data.size())
            return std::nullopt;
        args.emplace_back(data.substr(pos, *length));
        pos += *length;
    }
    return args;
}

} // namespace detail
} // namespace slidal::single_instance
