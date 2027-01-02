// SPDX-License-Identifier: GPL-3.0-or-later
// Local software decoder. All decoder objects die before entering guest code.
// Reference: Microsoft Learn, H.264 Video Decoder and IMFTransform.
#pragma once
#include <cstdint>
#include "video_trace.h"
#include <cstring>
#include <utility>
#include <vector>
#if defined(_WIN32) && defined(_MSC_VER) && !defined(S4_NO_MF_VIDEO)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <wrl/client.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "strmiids.lib")
#define S4_HAS_MF_VIDEO 1
#endif

namespace s4_video {
struct Packet { const uint8_t* bytes; uint32_t length; };
#ifdef S4_HAS_MF_VIDEO
using Microsoft::WRL::ComPtr;
// Trace rejected operations only. Preserve the exact HRESULT bits. No
// packet, pixel data or OS error text is included in the event.
inline bool accepted(const char* stage, HRESULT hr) {
    if (SUCCEEDED(hr)) return true;
    if (os::video_trace) os::video_trace(stage, 0., uint32_t(hr));
    return false;
}
inline bool layout_error(const char* stage) {
    if (os::video_trace) os::video_trace(stage, 0., 0);
    return false;
}
struct Runtime {
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool active = (com == RPC_E_CHANGED_MODE || accepted("mf-com", com)) &&
                  accepted("mf-startup", MFStartup(MF_VERSION, MFSTARTUP_LITE));
    ~Runtime() {
        if (active) MFShutdown();
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

inline bool sample(DWORD size, ComPtr<IMFSample>& s, const uint8_t* data = nullptr) {
    ComPtr<IMFMediaBuffer> b;
    if (!size || size > (64u << 20) || FAILED(MFCreateSample(&s)) ||
        FAILED(MFCreateMemoryBuffer(size, &b)) || FAILED(s->AddBuffer(b.Get()))) return false;
    if (data) {
        BYTE* p;
        if (FAILED(b->Lock(&p, nullptr, nullptr))) return false;
        std::memcpy(p, data, size);
        if (FAILED(b->Unlock()) || FAILED(b->SetCurrentLength(size))) return false;
    }
    return true;
}

struct Decoder {
    ComPtr<IMFTransform> codec;
    MFT_OUTPUT_STREAM_INFO info{};
    uint32_t stride = 0;
    const uint32_t width, height;
    static constexpr LONGLONG interval = 333333; // unique internal packet labels
    LONGLONG desired;
    // One caller-owned output allocation per format, confined to this
    // decode. The transform writes into it synchronously and pull copies
    // active bytes out before the next request. Keep a fresh sample for
    // each request so old timestamps and attributes can never carry over.
    ComPtr<IMFMediaBuffer> scratch{};
    bool output_sample(ComPtr<IMFSample>& out) {
        if (!scratch) {
            return sample(info.cbSize, out) && SUCCEEDED(out->GetBufferByIndex(0, &scratch));
        }
        return SUCCEEDED(scratch->SetCurrentLength(0)) &&
               SUCCEEDED(MFCreateSample(&out)) && SUCCEEDED(out->AddBuffer(scratch.Get()));
    }
    bool output_type() {
        scratch.Reset();
        for (DWORD i = 0; i < 32; ++i) {
            ComPtr<IMFMediaType> t;
            GUID format;
            if (!accepted("mf-output-enumeration", codec->GetOutputAvailableType(0, i, &t))) return false;
            if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &format)) || format != MFVideoFormat_NV12) continue;
            UINT32 w, h;
            if (!accepted("mf-output-size", MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h))) return false;
            if (w != width || h != height) return layout_error("mf-dimensions");
            if (!accepted("mf-output-type", codec->SetOutputType(0, t.Get(), 0)) ||
                !accepted("mf-output-info", codec->GetOutputStreamInfo(0, &info))) return false;
            stride = MFGetAttributeUINT32(t.Get(), MF_MT_DEFAULT_STRIDE, w);
            if (stride < width || stride > 16384) return layout_error("mf-stride");
            return true;
        }
        return layout_error("mf-no-nv12");
    }
    bool init() {
        if (!accepted("mf-create-decoder", CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&codec)))) return false;
        // No device manager, GPU surface or renderer. Prefer one CPU worker.
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(codec->GetAttributes(&attrs))) {
            attrs->SetUINT32(CODECAPI_AVDecVideoAcceleration_H264, 0);
            attrs->SetUINT32(CODECAPI_AVDecNumWorkerThreads, 1);
            // A display-order stream needs the decoder's reorder queue.
            if (desired >= 0) attrs->SetUINT32(CODECAPI_AVLowLatencyMode, 1);
        }
        ComPtr<IMFMediaType> t;
        return accepted("mf-media-type", MFCreateMediaType(&t)) &&
               accepted("mf-major-type", t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
               accepted("mf-subtype", t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264)) &&
               accepted("mf-frame-size", MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, width, height)) &&
               accepted("mf-frame-rate", MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, 30, 1)) &&
               accepted("mf-interlace", t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) &&
               accepted("mf-input-type", codec->SetInputType(0, t.Get(), 0)) && output_type() &&
               accepted("mf-begin-streaming", codec->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
               accepted("mf-start-stream", codec->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    }
    template<class Output>
    bool pull(std::vector<uint8_t>& nv12, Output& output) {
        for (int pass = 0; pass < 64; ++pass) {
            ComPtr<IMFSample> out;
            const bool supplies = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
            if (!supplies && !output_sample(out)) return false;
            MFT_OUTPUT_DATA_BUFFER buf{0, out.Get(), 0, nullptr};
            DWORD flags = 0;
            HRESULT hr = codec->ProcessOutput(0, 1, &buf, &flags);
            if (buf.pEvents) buf.pEvents->Release();
            if (supplies && buf.pSample) out.Attach(buf.pSample);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!output_type()) return false;
                continue;
            }
            if (!accepted("mf-process-output", hr)) return false;
            if (!out || (buf.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE)) return layout_error("mf-no-output");
            LONGLONG stamp;
            if (!accepted("mf-output-time", out->GetSampleTime(&stamp))) return false;
            if (desired >= 0 && stamp != desired) continue;
            if (stamp < 0 || stamp % interval != 0 || (desired >= 0 && !nv12.empty())) return false;
            ComPtr<IMFMediaBuffer> block;
            if (!accepted("mf-output-buffer", out->ConvertToContiguousBuffer(&block))) return false;
            const auto rows = height + height / 2;
            nv12.resize(width * rows);
            BYTE* p;
            DWORD size;
            if (!accepted("mf-lock-output", block->Lock(&p, nullptr, &size))) return false;
            const bool fits = size == stride * rows;
            if (fits) {
                for (uint32_t y = 0; y != rows; ++y)
                    std::memcpy(nv12.data() + y * width, p + y * stride, width);
            }
            if (!accepted("mf-unlock-output", block->Unlock())) return false;
            if (!fits) return layout_error("mf-output-length");
            if (!output(stamp / interval, std::as_const(nv12))) return false;
        }
        return false;
    }
};

template<class Output>
inline bool decode_packets(const std::vector<Packet>& packets, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& nv12, const uint32_t* presentation, Output& output) {
    if (packets.empty() || packets.size() > 256 || !width || !height || width > 2800 || height > 1408) return false;
    Runtime runtime;
    Decoder d{{}, {}, 0, width, height, presentation ? -1 : LONGLONG(packets.size() - 1) * Decoder::interval};
    if (!runtime.active || !d.init()) return false;
    for (uint32_t i = 0; i < packets.size(); ++i) {
        const auto packet = packets[i];
        const LONGLONG stamp = (presentation ? presentation[i] : i) * Decoder::interval;
        ComPtr<IMFSample> in;
        if (!packet.bytes || !sample(packet.length, in, packet.bytes) ||
            !accepted("mf-input-time", in->SetSampleTime(stamp)) ||
            !accepted("mf-input-duration", in->SetSampleDuration(Decoder::interval)) ||
            !accepted("mf-process-input", d.codec->ProcessInput(0, in.Get(), 0)) || !d.pull(nv12, output)) return false;
    }
    return accepted("mf-drain", d.codec->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0)) &&
           d.pull(nv12, output) && !nv12.empty();
}

inline bool decode(const std::vector<Packet>& packets, uint32_t width, uint32_t height,
                   std::vector<uint8_t>& nv12) {
    auto one = [](LONGLONG, const auto&) { return true; };
    nv12.clear();
    return decode_packets(packets, width, height, nv12, nullptr, one);
}
#else
inline bool decode(const std::vector<Packet>&, uint32_t, uint32_t, std::vector<uint8_t>& nv12) {
    nv12.clear();
    return false;
}
#endif

// Decode one independently seekable group in a single pass. Each packet
// carries its zero-based display index in the group. Consume on the host
// only, without suspending or calling the guest. The buffer is transient.
// A failure invalidates the group, including any already-delivered prefix.
template<class Output>
inline bool present_group(const std::vector<Packet>& packets, uint32_t width, uint32_t height,
                          const std::vector<uint32_t>& presentation, Output&& consume) {
#ifdef S4_HAS_MF_VIDEO
    if (packets.empty() || packets.size() > 256 || presentation.size() != packets.size()) return false;
    bool seen[256]{};
    for (auto index : presentation) {
        if (index >= packets.size() || seen[index]) return false;
        seen[index] = true;
    }
    uint32_t next = 0;
    auto emit = [&](LONGLONG index, const auto& picture) {
        if (index != next || next >= packets.size() || !consume(next, picture)) return false;
        ++next;
        return true;
    };
    std::vector<uint8_t> nv12;
    return decode_packets(packets, width, height, nv12, presentation.data(), emit) && next == packets.size();
#else
    (void)packets; (void)width; (void)height; (void)presentation; (void)consume;
    return false;
#endif
}
} // namespace s4_video
