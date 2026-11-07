#include "aac_mft.h"

#include <windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mmreg.h>

#include <algorithm>
#include <cstring>
#include <sstream>

namespace slidal::audio {

namespace {

constexpr DWORD k_input_buffer_bytes = 16384;
constexpr std::uint32_t k_max_silent_pushes = 64;
constexpr std::uint64_t k_aac_frame_samples = 1024;

} // namespace

AacMft::~AacMft()
{
    release();
    if (mf_started_)
        MFShutdown();
}

bool AacMft::fail(std::string message)
{
    failed_ = true;
    if (error_.empty())
        error_ = std::move(message);
    return false;
}

void AacMft::release()
{
    if (input_sample_)
        input_sample_->Release();
    if (input_buffer_)
        input_buffer_->Release();
    if (output_sample_)
        output_sample_->Release();
    if (output_buffer_)
        output_buffer_->Release();
    if (transform_)
        transform_->Release();
    input_sample_ = nullptr;
    input_buffer_ = nullptr;
    output_sample_ = nullptr;
    output_buffer_ = nullptr;
    transform_ = nullptr;
    fifo_.clear();
    fifo_pos_ = 0;
    stream_time_ = 0;
    pushes_without_output_ = 0;
    needs_input_ = true;
    failed_ = false;
    error_.clear();
}

bool AacMft::open(const Fmp4TrackConfig &config)
{
    release();
    if (CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_FALSE)
        CoUninitialize();
    if (!mf_started_ && FAILED(MFStartup(MF_VERSION, 0)))
        return fail("MFStartup failed");
    mf_started_ = true;

    const MFT_REGISTER_TYPE_INFO input_kind{MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate **activates = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT, &input_kind, nullptr,
                         &activates, &count))
        || count == 0) {
        if (activates)
            CoTaskMemFree(activates);
        return fail("no AAC decoder MFT available");
    }
    const HRESULT activated =
        activates[0]->ActivateObject(IID_IMFTransform, reinterpret_cast<void **>(&transform_));
    for (UINT32 i = 0; i < count; ++i)
        activates[i]->Release();
    CoTaskMemFree(activates);
    if (FAILED(activated))
        return fail("could not activate AAC decoder MFT");

    const std::size_t asc_bytes = config.audio_specific_config.size();
    std::vector<unsigned char> wfx(sizeof(HEAACWAVEINFO) + asc_bytes, 0);
    auto *format = reinterpret_cast<HEAACWAVEINFO *>(wfx.data());
    format->wfx.wFormatTag = WAVE_FORMAT_MPEG_HEAAC;
    format->wfx.nChannels = static_cast<WORD>(config.channels);
    format->wfx.nSamplesPerSec = static_cast<DWORD>(config.sample_rate);
    format->wfx.nAvgBytesPerSec = 0;
    format->wfx.nBlockAlign = 1;
    format->wfx.wBitsPerSample = 0;
    format->wfx.cbSize =
        static_cast<WORD>(sizeof(HEAACWAVEINFO) - sizeof(WAVEFORMATEX) + asc_bytes);
    format->wPayloadType = 0;
    format->wAudioProfileLevelIndication = 0;
    format->wStructType = 0;
    format->wReserved1 = 0;
    format->dwReserved2 = 0;
    std::memcpy(wfx.data() + sizeof(HEAACWAVEINFO), config.audio_specific_config.data(),
                asc_bytes);

    IMFMediaType *input = nullptr;
    if (FAILED(MFCreateMediaType(&input)))
        return fail("MFCreateMediaType failed");
    const HRESULT inited = MFInitMediaTypeFromWaveFormatEx(
        input, reinterpret_cast<const WAVEFORMATEX *>(wfx.data()),
        static_cast<UINT32>(wfx.size()));
    if (FAILED(inited)) {
        input->Release();
        return fail("AAC media type init failed");
    }
    const HRESULT typed = transform_->SetInputType(0, input, 0);
    input->Release();
    if (FAILED(typed))
        return fail("AAC input media type rejected");

    if (!configure_output())
        return false;
    transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    au_duration_ = k_aac_frame_samples * 10000000ULL / static_cast<std::uint64_t>(config.sample_rate);
    if (FAILED(MFCreateMemoryBuffer(k_input_buffer_bytes, &input_buffer_)))
        return fail("input buffer allocation failed");
    if (FAILED(MFCreateSample(&input_sample_)))
        return fail("input sample allocation failed");
    input_sample_->AddBuffer(input_buffer_);
    return true;
}

bool AacMft::configure_output()
{
    IMFMediaType *chosen = nullptr;
    output_float_ = false;
    for (UINT32 index = 0; index < 16; ++index) {
        IMFMediaType *available = nullptr;
        if (FAILED(transform_->GetOutputAvailableType(0, index, &available)))
            break;
        GUID subtype = GUID_NULL;
        available->GetGUID(MF_MT_SUBTYPE, &subtype);
        if (subtype == MFAudioFormat_Float) {
            if (chosen)
                chosen->Release();
            chosen = available;
            output_float_ = true;
            break;
        }
        if (subtype == MFAudioFormat_PCM && !chosen) {
            chosen = available;
            continue;
        }
        available->Release();
    }
    if (!chosen)
        return fail("no usable AAC output media type");
    UINT32 rate = 0;
    UINT32 channels = 0;
    chosen->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    chosen->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    sample_rate_ = static_cast<int>(rate);
    channels_ = static_cast<int>(channels);
    const HRESULT typed = transform_->SetOutputType(0, chosen, 0);
    chosen->Release();
    if (FAILED(typed))
        return fail("AAC output media type rejected");

    MFT_OUTPUT_STREAM_INFO info{};
    if (FAILED(transform_->GetOutputStreamInfo(0, &info)))
        return fail("GetOutputStreamInfo failed");
    provides_output_ = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    output_buffer_size_ = info.cbSize;
    if (!provides_output_) {
        if (output_buffer_size_ == 0)
            return fail("MFT reports zero output buffer size");
        if (FAILED(MFCreateMemoryBuffer(output_buffer_size_, &output_buffer_)))
            return fail("output buffer allocation failed");
        if (FAILED(MFCreateSample(&output_sample_)))
            return fail("output sample allocation failed");
        output_sample_->AddBuffer(output_buffer_);
    }
    return true;
}

bool AacMft::push(const unsigned char *access_unit, std::size_t bytes)
{
    if (failed_)
        return false;
    if (bytes == 0 || bytes > k_input_buffer_bytes)
        return fail("access unit size out of range");
    BYTE *data = nullptr;
    DWORD max_length = 0;
    if (FAILED(input_buffer_->Lock(&data, &max_length, nullptr)))
        return fail("input buffer lock failed");
    std::memcpy(data, access_unit, bytes);
    input_buffer_->Unlock();
    input_buffer_->SetCurrentLength(static_cast<DWORD>(bytes));
    input_sample_->SetSampleTime(static_cast<LONGLONG>(stream_time_));
    input_sample_->SetSampleDuration(static_cast<LONGLONG>(au_duration_));
    stream_time_ += au_duration_;
    HRESULT hr = transform_->ProcessInput(0, input_sample_, 0);
    if (hr == MF_E_NOTACCEPTING) {
        drain_output();
        hr = transform_->ProcessInput(0, input_sample_, 0);
        if (FAILED(hr))
            return fail("MFT input queue did not drain");
    }
    if (FAILED(hr))
        return fail("ProcessInput failed");
    needs_input_ = false;
    if (++pushes_without_output_ > k_max_silent_pushes)
        return fail("decoder produced no output");
    return true;
}

std::uint64_t AacMft::pull(float *destination, std::uint64_t frames)
{
    if (failed_)
        return 0;
    std::uint64_t filled = 0;
    int idle = 0;
    while (filled < frames) {
        if (fifo_pos_ < fifo_.size()) {
            const std::size_t available = fifo_.size() - fifo_pos_;
            const std::size_t wanted =
                static_cast<std::size_t>((frames - filled) * channels_);
            const std::size_t take = std::min<std::size_t>(available, wanted);
            std::memcpy(destination + filled * channels_, fifo_.data() + fifo_pos_,
                        take * sizeof(float));
            fifo_pos_ += take;
            filled += take / channels_;
            if (fifo_pos_ >= fifo_.size()) {
                fifo_.clear();
                fifo_pos_ = 0;
            }
            continue;
        }
        if (needs_input_)
            break;
        if (!drain_output())
            break;
        if (fifo_pos_ >= fifo_.size() && ++idle > 16)
            break;
    }
    return filled;
}

bool AacMft::drain_output()
{
    MFT_OUTPUT_DATA_BUFFER output{};
    output.dwStreamID = 0;
    if (!provides_output_) {
        if (output_buffer_)
            output_buffer_->SetCurrentLength(0);
        output.pSample = output_sample_;
    }
    DWORD out_status = 0;
    const HRESULT hr = transform_->ProcessOutput(0, 1, &output, &out_status);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
        needs_input_ = true;
        return false;
    }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        fifo_.clear();
        fifo_pos_ = 0;
        if (!configure_output())
            return false;
        return true;
    }
    if (FAILED(hr)) {
        std::ostringstream details;
        details << "ProcessOutput failed (0x" << std::hex << static_cast<UINT32>(hr) << ")";
        return fail(details.str());
    }
    if (output.pEvents)
        output.pEvents->Release();
    IMFSample *sample = provides_output_ ? output.pSample : output_sample_;
    if (!sample)
        return fail("ProcessOutput returned no sample");
    IMFMediaBuffer *buffer = nullptr;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer)))
        return fail("output buffer access failed");
    BYTE *data = nullptr;
    DWORD length = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &length))) {
        buffer->Release();
        return fail("output buffer lock failed");
    }
    if (output_float_) {
        const std::size_t floats = length / sizeof(float);
        fifo_.insert(fifo_.end(), reinterpret_cast<const float *>(data),
                     reinterpret_cast<const float *>(data) + floats);
    } else {
        const std::size_t samples = length / sizeof(std::int16_t);
        const std::int16_t *pcm = reinterpret_cast<const std::int16_t *>(data);
        fifo_.reserve(fifo_.size() + samples);
        for (std::size_t i = 0; i < samples; ++i)
            fifo_.push_back(static_cast<float>(pcm[i]) / 32768.0f);
    }
    buffer->Unlock();
    buffer->Release();
    if (provides_output_)
        sample->Release();
    pushes_without_output_ = 0;
    return true;
}

} // namespace slidal::audio
