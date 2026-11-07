#include "fmp4_demux.h"

#include <algorithm>
#include <cstring>

namespace slidal::audio {

namespace {

constexpr std::uint32_t fourcc(const char *s)
{
    return (std::uint32_t(s[0]) << 24) | (std::uint32_t(s[1]) << 16)
         | (std::uint32_t(s[2]) << 8) | std::uint32_t(s[3]);
}

constexpr std::uint32_t k_moov = fourcc("moov");
constexpr std::uint32_t k_trak = fourcc("trak");
constexpr std::uint32_t k_tkhd = fourcc("tkhd");
constexpr std::uint32_t k_mdia = fourcc("mdia");
constexpr std::uint32_t k_mdhd = fourcc("mdhd");
constexpr std::uint32_t k_hdlr = fourcc("hdlr");
constexpr std::uint32_t k_minf = fourcc("minf");
constexpr std::uint32_t k_stbl = fourcc("stbl");
constexpr std::uint32_t k_stsd = fourcc("stsd");
constexpr std::uint32_t k_mp4a = fourcc("mp4a");
constexpr std::uint32_t k_wave = fourcc("wave");
constexpr std::uint32_t k_esds = fourcc("esds");
constexpr std::uint32_t k_moof = fourcc("moof");
constexpr std::uint32_t k_traf = fourcc("traf");
constexpr std::uint32_t k_tfhd = fourcc("tfhd");
constexpr std::uint32_t k_tfdt = fourcc("tfdt");
constexpr std::uint32_t k_trun = fourcc("trun");
constexpr std::uint32_t k_mdat = fourcc("mdat");
constexpr std::uint32_t k_soun = fourcc("soun");

constexpr std::uint64_t k_max_box_bytes = 8ull * 1024 * 1024;
constexpr std::uint32_t k_max_au_bytes = 64u * 1024;

std::uint16_t be16(const unsigned char *p)
{
    return std::uint16_t((std::uint16_t(p[0]) << 8) | std::uint16_t(p[1]));
}

std::uint32_t be24(const unsigned char *p)
{
    return (std::uint32_t(p[0]) << 16) | (std::uint32_t(p[1]) << 8) | std::uint32_t(p[2]);
}

std::uint32_t be32(const unsigned char *p)
{
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16)
         | (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

std::uint64_t be64(const unsigned char *p)
{
    return (std::uint64_t(be32(p)) << 32) | be32(p + 4);
}

std::vector<Fmp4Box> child_boxes(const unsigned char *data, std::uint64_t begin,
                                 std::uint64_t end)
{
    std::vector<Fmp4Box> boxes;
    std::uint64_t at = begin;
    while (at + 8 <= end) {
        const std::uint32_t size = be32(data + at);
        const std::uint32_t type = be32(data + at + 4);
        std::uint64_t header = 8;
        std::uint64_t wide = size;
        if (size == 1) {
            if (at + 16 > end)
                return {};
            wide = be64(data + at + 8);
            header = 16;
        } else if (size == 0) {
            wide = end - at;
        }
        if (wide < header || at + wide > end)
            return {};
        boxes.push_back({type, at, at + header, at + wide});
        at += wide;
    }
    if (at != end)
        return {};
    return boxes;
}

const Fmp4Box *find_box(const std::vector<Fmp4Box> &boxes, std::uint32_t type)
{
    for (const Fmp4Box &box : boxes)
        if (box.type == type)
            return &box;
    return nullptr;
}

bool descriptor_at(const unsigned char *data, std::uint64_t end, std::uint64_t &at,
                   std::uint8_t &tag, std::uint64_t &size)
{
    if (at + 2 > end)
        return false;
    tag = data[at++];
    size = 0;
    for (int i = 0; i < 4; ++i) {
        if (at >= end)
            return false;
        const std::uint8_t byte = data[at++];
        size = (size << 7) | (byte & 0x7fu);
        if (!(byte & 0x80))
            break;
    }
    return at + size <= end;
}

} // namespace

bool Fmp4Demux::fail(std::string message)
{
    failed_ = true;
    if (error_.empty())
        error_ = std::move(message);
    return false;
}

bool Fmp4Demux::read_exact(std::uint64_t offset, unsigned char *destination, std::size_t bytes)
{
    std::size_t filled = 0;
    while (filled < bytes) {
        const std::size_t taken =
            reader_->read_at(offset + filled, destination + filled, bytes - filled);
        if (taken == 0)
            return false;
        filled += taken;
    }
    return true;
}

bool Fmp4Demux::next_box(Fmp4Box &box)
{
    unsigned char header[8];
    if (!read_exact(cursor_, header, 8))
        return fail("unexpected end of stream reading box header");
    const std::uint32_t size = be32(header);
    box.type = be32(header + 4);
    box.start = cursor_;
    if (size == 1) {
        unsigned char wide[8];
        if (!read_exact(cursor_ + 8, wide, 8))
            return fail("unexpected end of stream reading largesize");
        const std::uint64_t large = be64(wide);
        if (large < 16)
            return fail("invalid largesize box");
        box.payload = cursor_ + 16;
        box.end = cursor_ + large;
    } else if (size == 0) {
        return fail("unbounded box size");
    } else if (size < 8) {
        return fail("invalid box size");
    } else {
        box.payload = cursor_ + 8;
        box.end = cursor_ + size;
    }
    return true;
}

bool Fmp4Demux::box_body(const Fmp4Box &box, std::vector<unsigned char> &body)
{
    const std::uint64_t bytes = box.end - box.payload;
    if (bytes > k_max_box_bytes)
        return fail("box exceeds size limit");
    body.resize(static_cast<std::size_t>(bytes));
    return read_exact(box.payload, body.data(), static_cast<std::size_t>(bytes))
           || fail("unexpected end of stream reading box body");
}

bool Fmp4Demux::open(Fmp4ByteReader &reader)
{
    reader_ = &reader;
    cursor_ = 0;
    decode_time_ = 0;
    config_ = Fmp4TrackConfig{};
    for (;;) {
        Fmp4Box box;
        if (!next_box(box))
            return false;
        cursor_ = box.end;
        if (box.type == k_mdat)
            return fail("init segment has no moov");
        if (cursor_ > k_max_box_bytes)
            return fail("init segment too large");
        if (box.type != k_moov)
            continue;
        std::vector<unsigned char> body;
        if (!box_body(box, body))
            return false;
        if (!parse_moov(body.data(), 0, body.size()))
            return false;
        break;
    }
    if (config_.sample_rate <= 0 || config_.channels <= 0 || config_.media_timescale == 0
        || config_.audio_specific_config.empty())
        return fail("init segment lacks a usable audio track");
    return true;
}

bool Fmp4Demux::open_media(Fmp4ByteReader &reader)
{
    reader_ = &reader;
    cursor_ = 0;
    decode_time_ = 0;
    config_ = Fmp4TrackConfig{};
    failed_ = false;
    error_.clear();
    return true;
}

bool Fmp4Demux::next_batch(std::vector<Fmp4AccessUnit> &aus)
{
    aus.clear();
    if (failed_)
        return false;
    bool have_moof = false;
    for (;;) {
        Fmp4Box box;
        if (!next_box(box))
            return false;
        cursor_ = box.end;
        if (box.type == k_moof) {
            std::vector<unsigned char> body;
            if (!box_body(box, body))
                return false;
            if (!parse_moof(body, box.start, aus))
                return false;
            have_moof = true;
            continue;
        }
        if (box.type == k_mdat) {
            if (!have_moof)
                return fail("mdat without moof");
            return true;
        }
    }
}

bool Fmp4Demux::parse_moov(const unsigned char *data, std::uint64_t begin, std::uint64_t end)
{
    for (const Fmp4Box &box : child_boxes(data, begin, end))
        if (box.type == k_trak && !parse_trak(data, box.payload, box.end))
            return false;
    return !failed_;
}

bool Fmp4Demux::parse_trak(const unsigned char *data, std::uint64_t begin, std::uint64_t end)
{
    for (const Fmp4Box &box : child_boxes(data, begin, end)) {
        const unsigned char *p = data + box.payload;
        if (box.type == k_tkhd) {
            if (box.end - box.payload < 20)
                return fail("tkhd truncated");
            config_.track_id = p[0] == 1 ? be32(p + 20) : be32(p + 12);
        } else if (box.type == k_mdia) {
            for (const Fmp4Box &child : child_boxes(data, box.payload, box.end)) {
                const unsigned char *q = data + child.payload;
                if (child.type == k_mdhd) {
                    if (child.end - child.payload < 20)
                        return fail("mdhd truncated");
                    config_.media_timescale = q[0] == 1 ? be32(q + 20) : be32(q + 12);
                } else if (child.type == k_hdlr) {
                    if (child.end - child.payload < 12)
                        return fail("hdlr truncated");
                    if (be32(q + 8) != k_soun)
                        return fail("track handler is not audio");
                } else if (child.type == k_minf) {
                    const std::vector<Fmp4Box> minf_boxes =
                        child_boxes(data, child.payload, child.end);
                    const Fmp4Box *stbl = find_box(minf_boxes, k_stbl);
                    if (!stbl)
                        return fail("no stbl in minf");
                    const std::vector<Fmp4Box> stbl_boxes =
                        child_boxes(data, stbl->payload, stbl->end);
                    const Fmp4Box *stsd = find_box(stbl_boxes, k_stsd);
                    if (!stsd)
                        return fail("no stsd in stbl");
                    if (!parse_stsd(data, stsd->payload, stsd->end))
                        return false;
                }
            }
        }
    }
    return !failed_;
}

bool Fmp4Demux::parse_stsd(const unsigned char *data, std::uint64_t begin, std::uint64_t end)
{
    if (end - begin < 8)
        return fail("stsd truncated");
    const std::vector<Fmp4Box> entries = child_boxes(data, begin + 8, end);
    if (entries.empty())
        return fail("stsd has no sample entries");
    const Fmp4Box &entry = entries.front();
    if (entry.type != k_mp4a)
        return fail("unsupported sample entry codec");
    config_.codec = Fmp4Codec::aac;
    return parse_sample_entry(data, entry.payload, entry.end);
}

bool Fmp4Demux::parse_sample_entry(const unsigned char *data, std::uint64_t begin,
                                   std::uint64_t end)
{
    if (end - begin < 28)
        return fail("audio sample entry truncated");
    config_.channels = be16(data + begin + 16);
    config_.sample_rate = be32(data + begin + 24) >> 16;
    for (const Fmp4Box &child : child_boxes(data, begin + 28, end)) {
        if (child.type == k_esds) {
            if (!parse_esds(data, child.payload, child.end))
                return false;
        } else if (child.type == k_wave) {
            for (const Fmp4Box &inner : child_boxes(data, child.payload, child.end))
                if (inner.type == k_esds && !parse_esds(data, inner.payload, inner.end))
                    return false;
        }
    }
    return !failed_;
}

bool Fmp4Demux::parse_esds(const unsigned char *data, std::uint64_t begin, std::uint64_t end)
{
    std::uint64_t at = begin + 4;
    std::uint8_t tag = 0;
    std::uint64_t size = 0;
    if (at >= end || !descriptor_at(data, end, at, tag, size) || tag != 3)
        return fail("esds: missing ES descriptor");
    if (at + 3 > end)
        return fail("esds: ES descriptor truncated");
    at += 2;
    const std::uint8_t es_flags = data[at++];
    if (es_flags & 0x80)
        at += 2;
    if (es_flags & 0x40) {
        if (at >= end)
            return fail("esds: ES descriptor truncated");
        at += 1 + data[at];
    }
    if (es_flags & 0x20)
        at += 2;
    if (!descriptor_at(data, end, at, tag, size) || tag != 4)
        return fail("esds: missing DecoderConfigDescriptor");
    const std::uint64_t decoder_end = at + size;
    if (decoder_end > end || at + 13 > decoder_end)
        return fail("esds: DecoderConfigDescriptor truncated");
    if (data[at] != 0x40)
        return fail("esds: unsupported objectTypeIndication");
    at += 13;
    if (!descriptor_at(data, decoder_end, at, tag, size) || tag != 5)
        return fail("esds: missing AudioSpecificConfig");
    if (at + size > decoder_end)
        return fail("esds: AudioSpecificConfig truncated");
    config_.audio_specific_config.assign(data + at, data + at + size);
    return true;
}

bool Fmp4Demux::parse_moof(const std::vector<unsigned char> &body, std::uint64_t absolute_start,
                           std::vector<Fmp4AccessUnit> &aus)
{
    const unsigned char *data = body.data();
    const std::uint64_t end = body.size();
    std::uint64_t moof_duration = 0;
    bool matched = false;

    for (const Fmp4Box &traf : child_boxes(data, 0, end)) {
        if (traf.type != k_traf)
            continue;
        std::uint32_t tfhd_flags = 0;
        std::uint32_t default_duration = 0;
        std::uint32_t default_size = 0;
        std::uint64_t base_data_offset = 0;
        std::uint64_t traf_track_id = 0;
        std::uint64_t time = decode_time_;
        std::uint64_t traf_start = decode_time_;
        bool have_tfhd = false;
        bool traf_emitted = false;

        for (const Fmp4Box &child : child_boxes(data, traf.payload, traf.end)) {
            const unsigned char *p = data + child.payload;
            const std::uint64_t span = child.end - child.payload;
            if (child.type == k_tfhd) {
                if (span < 8)
                    return fail("tfhd truncated");
                tfhd_flags = be24(p + 1);
                std::uint64_t at = child.payload + 4;
                traf_track_id = be32(data + at);
                at += 4;
                if (tfhd_flags & 0x1) {
                    if (at + 8 > child.end)
                        return fail("tfhd truncated");
                    base_data_offset = be64(data + at);
                    at += 8;
                }
                if (tfhd_flags & 0x2)
                    at += 4;
                if (tfhd_flags & 0x8) {
                    if (at + 4 > child.end)
                        return fail("tfhd truncated");
                    default_duration = be32(data + at);
                    at += 4;
                }
                if (tfhd_flags & 0x10) {
                    if (at + 4 > child.end)
                        return fail("tfhd truncated");
                    default_size = be32(data + at);
                    at += 4;
                }
                if (tfhd_flags & 0x20)
                    at += 4;
                if (at > child.end)
                    return fail("tfhd truncated");
                have_tfhd = true;
                continue;
            }
            if (child.type == k_tfdt) {
                if (span < 8)
                    return fail("tfdt truncated");
                time = p[0] == 1 ? be64(p + 4) : be32(p + 4);
                continue;
            }
            if (child.type != k_trun)
                continue;
            if (!have_tfhd)
                return fail("trun precedes tfhd");
            if (config_.track_id != 0 && traf_track_id != config_.track_id)
                continue;
            if (span < 8)
                return fail("trun truncated");
            const std::uint32_t flags = be24(p + 1);
            const std::uint32_t count = be32(p + 4);
            std::uint64_t at = child.payload + 8;
            std::int64_t data_offset = 0;
            if (flags & 0x001) {
                if (at + 4 > child.end)
                    return fail("trun truncated");
                data_offset = std::int32_t(be32(data + at));
                at += 4;
            }
            if (data_offset < 0)
                return fail("negative trun data offset");
            if (flags & 0x004)
                at += 4;
            const bool per_duration = flags & 0x100;
            const bool per_size = flags & 0x200;
            const std::uint32_t stride = (per_duration ? 4 : 0) + (per_size ? 4 : 0)
                                       + (flags & 0x400 ? 4 : 0) + (flags & 0x800 ? 4 : 0);
            const std::uint64_t region =
                ((tfhd_flags & 0x20000) || !(tfhd_flags & 0x1) ? absolute_start
                                                               : base_data_offset)
                + std::uint64_t(data_offset);
            std::uint64_t au_offset = region;
            for (std::uint32_t i = 0; i < count; ++i) {
                if (at + stride > child.end)
                    return fail("trun records truncated");
                const std::uint32_t duration =
                    per_duration ? be32(data + at) : default_duration;
                const std::uint32_t size =
                    per_size ? be32(data + at + (per_duration ? 4 : 0)) : default_size;
                if (size == 0)
                    return fail("trun sample without size");
                if (size > k_max_au_bytes)
                    return fail("trun sample size out of range");
                aus.push_back(Fmp4AccessUnit{au_offset, size, time});
                au_offset += size;
                time += duration;
                at += stride;
            }
            traf_emitted = true;
            matched = true;
        }
        if (traf_emitted)
            moof_duration += time - traf_start;
    }
    if (!matched)
        return fail("moof has no samples for the configured track");
    decode_time_ += moof_duration;
    return true;
}

} // namespace slidal::audio
