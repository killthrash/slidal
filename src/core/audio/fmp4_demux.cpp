#include "fmp4_demux.h"

#include <Ap4.h>

namespace slidal::audio {

class Fmp4Demux::ReaderByteStream final : public AP4_ByteStream {
public:
    explicit ReaderByteStream(Fmp4ByteReader &reader) : reader_(reader) {}

    AP4_Result ReadPartial(void *buffer, AP4_Size bytes_to_read,
                           AP4_Size &bytes_read) override
    {
        bytes_read = static_cast<AP4_Size>(reader_.read_at(
            position_, static_cast<unsigned char *>(buffer), bytes_to_read));
        if (bytes_read == 0)
            return AP4_ERROR_EOS;
        position_ += bytes_read;
        return AP4_SUCCESS;
    }

    AP4_Result WritePartial(const void *, AP4_Size, AP4_Size &) override
    {
        return AP4_ERROR_WRITE_FAILED;
    }

    AP4_Result Seek(AP4_Position position) override
    {
        position_ = position;
        return AP4_SUCCESS;
    }

    AP4_Result Tell(AP4_Position &position) override
    {
        position = position_;
        return AP4_SUCCESS;
    }

    AP4_Result GetSize(AP4_LargeSize &) override { return AP4_ERROR_NOT_SUPPORTED; }

    void AddReference() override {}
    void Release() override {}

private:
    Fmp4ByteReader &reader_;
    AP4_Position position_{0};
};

Fmp4Demux::Fmp4Demux() = default;
Fmp4Demux::~Fmp4Demux() = default;

bool Fmp4Demux::fail(std::string message)
{
    failed_ = true;
    if (error_.empty())
        error_ = std::move(message);
    return false;
}

bool Fmp4Demux::open(Fmp4ByteReader &reader)
{
    stream_ = std::make_unique<ReaderByteStream>(reader);
    AP4_AtomFactory factory;
    AP4_Atom *atom = nullptr;
    bool have_moov = false;
    while (AP4_SUCCEEDED(factory.CreateAtomFromStream(*stream_, atom))) {
        if (atom->GetType() == AP4_ATOM_TYPE_MOOV) {
            AP4_MoovAtom *moov = AP4_DYNAMIC_CAST(AP4_MoovAtom, atom);
            if (!moov) {
                delete atom;
                return fail("init: moov parse failed");
            }
            movie_ = std::unique_ptr<AP4_Movie>(new AP4_Movie(moov, *stream_, true));
            have_moov = true;
            break;
        }
        delete atom;
    }
    if (!have_moov)
        return fail("init segment has no moov");

    AP4_Track *track = movie_->GetTrack(AP4_Track::TYPE_AUDIO);
    if (!track)
        return fail("init segment lacks a usable audio track");

    config_.track_id = track->GetId();
    config_.media_timescale = track->GetMediaTimeScale();
    config_.codec = Fmp4Codec::aac;

    AP4_SampleDescription *desc = track->GetSampleDescription(0);

    AP4_MpegAudioSampleDescription *audio =
        AP4_DYNAMIC_CAST(AP4_MpegAudioSampleDescription, desc);
    if (!audio)
        return fail("init: audio track has no audio sample entry");
    config_.sample_rate = audio->GetSampleRate();
    config_.channels = audio->GetChannelCount();

    const AP4_DataBuffer &info = audio->GetDecoderInfo();
    if (info.GetDataSize() == 0)
        return fail("init: no AudioSpecificConfig");
    config_.audio_specific_config.assign(info.GetData(), info.GetData() + info.GetDataSize());
    return true;
}

bool Fmp4Demux::open_media(Fmp4ByteReader &reader)
{
    stream_ = std::make_unique<ReaderByteStream>(reader);
    return true;
}

bool Fmp4Demux::next_batch(std::vector<Fmp4AccessUnit> &aus)
{
    if (failed_)
        return false;
    aus.clear();

    AP4_AtomFactory factory;
    AP4_ContainerAtom *moof = nullptr;
    AP4_Position moof_offset = 0;
    AP4_Position payload_offset = 0;
    for (;;) {
        AP4_Position atom_start = 0;
        stream_->Tell(atom_start);
        AP4_Atom *atom = nullptr;
        const AP4_Result result = factory.CreateAtomFromStream(*stream_, atom);
        if (AP4_FAILED(result))
            return fail("fragment stream ended unexpectedly");
        if (atom->GetType() == AP4_ATOM_TYPE_MOOF) {
            moof_offset = atom_start;
            moof = AP4_DYNAMIC_CAST(AP4_ContainerAtom, atom);
            if (!moof) {
                delete atom;
                return fail("moof parse failed");
            }
            continue;
        }
        if (atom->GetType() == AP4_ATOM_TYPE_MDAT) {
            stream_->Tell(payload_offset);
            const AP4_Position end = atom_start + atom->GetSize();
            delete atom;
            if (moof) {
                stream_->Seek(end);
                break;
            }
            stream_->Seek(end);
            continue;
        }
        const AP4_Position end = atom_start + atom->GetSize();
        delete atom;
        stream_->Seek(end);
    }
    AP4_MovieFragment fragment(moof);
    AP4_FragmentSampleTable *table = nullptr;
    const AP4_Result created =
        fragment.CreateSampleTable(movie_.get(), config_.track_id, stream_.get(), moof_offset,
                                   payload_offset, 0, table);
    if (AP4_FAILED(created) || !table)
        return fail("fragment has no sample table for the audio track");

    const AP4_Cardinal count = table->GetSampleCount();
    aus.reserve(count);
    for (AP4_Cardinal index = 0; index < count; ++index) {
        AP4_Sample sample;
        if (AP4_FAILED(table->GetSample(index, sample))) {
            delete table;
            return fail("fragment sample read failed");
        }
        aus.push_back(Fmp4AccessUnit{sample.GetOffset(), sample.GetSize(), sample.GetDts()});
    }
    delete table;
    return true;
}

} // namespace slidal::audio
