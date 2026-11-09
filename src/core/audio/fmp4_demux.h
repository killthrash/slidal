#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class AP4_Movie;
class AP4_MoovAtom;

namespace slidal::audio {

class Fmp4ByteReader {
public:
    virtual ~Fmp4ByteReader() = default;
    virtual std::size_t read_at(std::uint64_t offset, unsigned char *destination,
                                std::size_t bytes) = 0;
};

struct Fmp4Box {
    std::uint32_t type{0};
    std::uint64_t start{0};
    std::uint64_t payload{0};
    std::uint64_t end{0};
};

enum class Fmp4Codec { aac };

struct Fmp4TrackConfig {
    Fmp4Codec codec{Fmp4Codec::aac};
    int sample_rate{0};
    int channels{0};
    std::vector<unsigned char> audio_specific_config;
    std::uint64_t media_timescale{0};
    std::uint64_t track_id{0};
};

struct Fmp4AccessUnit {
    std::uint64_t offset{0};
    std::uint32_t size{0};
    std::uint64_t decode_time{0};
};

class Fmp4Demux {
public:
    Fmp4Demux() = default;
    ~Fmp4Demux();
    Fmp4Demux(const Fmp4Demux &) = delete;
    Fmp4Demux &operator=(const Fmp4Demux &) = delete;

    bool open(Fmp4ByteReader &reader);
    bool open_media(Fmp4ByteReader &reader);
    bool next_batch(std::vector<Fmp4AccessUnit> &aus);

    [[nodiscard]] const Fmp4TrackConfig &config() const { return config_; }
    [[nodiscard]] bool failed() const { return failed_; }
    [[nodiscard]] const std::string &error() const { return error_; }

private:
    class ReaderByteStream;
    [[nodiscard]] bool fail(std::string message);

    ReaderByteStream *stream_{nullptr};
    AP4_Movie *movie_{nullptr};
    AP4_MoovAtom *moov_{nullptr};
    Fmp4TrackConfig config_;
    bool failed_{false};
    std::string error_;
};

} // namespace slidal::audio
