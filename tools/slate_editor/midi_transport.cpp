/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "midi_transport.h"
#include "wire_protocol.h"

#if defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>

namespace slate_editor {
namespace {

constexpr size_t kInputBufferCount = 16u;
constexpr size_t kInputBufferBytes = 512u;

std::string wide_to_utf8(const wchar_t* wide) {
    if (!wide || !*wide) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

bool contains_ci(const std::string& haystack, const char* needle) {
    const size_t nlen = std::strlen(needle);
    if (nlen == 0 || haystack.size() < nlen) return false;
    for (size_t i = 0; i + nlen <= haystack.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < nlen; ++j) {
            char a = haystack[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

} // namespace

struct WinMmTransport::Impl {
    HMIDIIN in_handle{nullptr};
    HMIDIOUT out_handle{nullptr};
    std::array<MIDIHDR, kInputBufferCount> headers{};
    std::array<std::array<uint8_t, kInputBufferBytes>, kInputBufferCount> buffers{};
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::vector<uint8_t>> rx_queue;
    std::vector<uint8_t> partial;
    bool closing{false};

    static void CALLBACK midi_in_proc(HMIDIIN handle, UINT msg, DWORD_PTR instance, DWORD_PTR param1, DWORD_PTR) {
        if (msg != MIM_LONGDATA && msg != MIM_LONGERROR) return;
        auto* self = reinterpret_cast<Impl*>(instance);
        auto* hdr = reinterpret_cast<MIDIHDR*>(param1);
        if (!self || !hdr) return;
        std::unique_lock<std::mutex> lock(self->mutex);
        if (self->closing) return;
        if (msg == MIM_LONGDATA && hdr->dwBytesRecorded > 0) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(hdr->lpData);
            for (DWORD i = 0; i < hdr->dwBytesRecorded; ++i) {
                const uint8_t b = bytes[i];
                if (b == kSysexStart) {
                    self->partial.clear();
                    self->partial.push_back(b);
                } else if (!self->partial.empty()) {
                    self->partial.push_back(b);
                    if (b == kSysexEnd) {
                        if (self->rx_queue.size() < 64u) self->rx_queue.push_back(self->partial);
                        self->partial.clear();
                        self->cv.notify_one();
                    } else if (self->partial.size() > 512u) {
                        self->partial.clear();
                    }
                }
            }
        }
        hdr->dwBytesRecorded = 0;
        if (!self->closing) midiInAddBuffer(handle, hdr, sizeof(MIDIHDR));
    }
};

WinMmTransport::WinMmTransport() : impl_(new Impl()) {}
WinMmTransport::~WinMmTransport() {
    close();
    delete impl_;
}

std::vector<MidiEndpoint> WinMmTransport::enumerate_candidates() {
    std::vector<std::string> ins, outs;
    const UINT num_in = midiInGetNumDevs();
    for (UINT i = 0; i < num_in; ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
            ins.push_back(wide_to_utf8(caps.szPname));
    }
    const UINT num_out = midiOutGetNumDevs();
    for (UINT i = 0; i < num_out; ++i) {
        MIDIOUTCAPSW caps{};
        if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
            outs.push_back(wide_to_utf8(caps.szPname));
    }
    std::vector<MidiEndpoint> candidates;
    // Prefer dedicated cable 1 pairs (MIDIIN2 (Slate) / MIDIOUT2 (Slate) or any second Slate pair).
    for (const auto& in_name : ins) {
        if (contains_ci(in_name, "MIDIIN2") && contains_ci(in_name, "Slate")) {
            for (const auto& out_name : outs) {
                if (contains_ci(out_name, "MIDIOUT2") && contains_ci(out_name, "Slate"))
                    candidates.push_back({in_name, out_name, true});
            }
        }
    }
    // Also pair any exact-name MIDIIN2/MIDIOUT2 ports (e.g. non-Slate label before identify confirms Slate).
    for (const auto& in_name : ins) {
        if (!contains_ci(in_name, "MIDIIN2")) continue;
        std::string expected_out = in_name;
        const size_t pos = expected_out.find("MIDIIN2");
        if (pos != std::string::npos) expected_out.replace(pos, 7u, "MIDIOUT2");
        if (std::find(outs.begin(), outs.end(), expected_out) != outs.end()) {
            const bool dup = std::any_of(candidates.begin(), candidates.end(), [&](const MidiEndpoint& e) {
                return e.in_name == in_name && e.out_name == expected_out;
            });
            if (!dup) candidates.push_back({in_name, expected_out, true});
        }
    }
    // Fallback: exact matching port names (excluding Microsoft GS Wavetable Synth).
    for (const auto& in_name : ins) {
        if (contains_ci(in_name, "Wavetable")) continue;
        if (std::find(outs.begin(), outs.end(), in_name) != outs.end())
            candidates.push_back({in_name, in_name, false});
    }
    return candidates;
}

bool WinMmTransport::open(const MidiEndpoint& endpoint) {
    close();
    UINT in_id = UINT_MAX;
    const UINT num_in = midiInGetNumDevs();
    for (UINT i = 0; i < num_in; ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR &&
            wide_to_utf8(caps.szPname) == endpoint.in_name) {
            in_id = i;
            break;
        }
    }
    UINT out_id = UINT_MAX;
    const UINT num_out = midiOutGetNumDevs();
    for (UINT i = 0; i < num_out; ++i) {
        MIDIOUTCAPSW caps{};
        if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR &&
            wide_to_utf8(caps.szPname) == endpoint.out_name) {
            out_id = i;
            break;
        }
    }
    if (in_id == UINT_MAX || out_id == UINT_MAX) return false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->closing = false;
        impl_->rx_queue.clear();
        impl_->partial.clear();
    }
    if (midiOutOpen(&impl_->out_handle, out_id, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        impl_->out_handle = nullptr;
        return false;
    }
    if (midiInOpen(&impl_->in_handle, in_id, reinterpret_cast<DWORD_PTR>(&Impl::midi_in_proc),
                   reinterpret_cast<DWORD_PTR>(impl_), CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
        midiOutClose(impl_->out_handle);
        impl_->out_handle = nullptr;
        impl_->in_handle = nullptr;
        return false;
    }
    for (size_t i = 0; i < kInputBufferCount; ++i) {
        auto& hdr = impl_->headers[i];
        hdr = {};
        hdr.lpData = reinterpret_cast<LPSTR>(impl_->buffers[i].data());
        hdr.dwBufferLength = static_cast<DWORD>(impl_->buffers[i].size());
        if (midiInPrepareHeader(impl_->in_handle, &hdr, sizeof(MIDIHDR)) != MMSYSERR_NOERROR ||
            midiInAddBuffer(impl_->in_handle, &hdr, sizeof(MIDIHDR)) != MMSYSERR_NOERROR) {
            close();
            return false;
        }
    }
    if (midiInStart(impl_->in_handle) != MMSYSERR_NOERROR) {
        close();
        return false;
    }
    return true;
}

void WinMmTransport::close() {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->closing = true;
        impl_->cv.notify_all();
    }
    if (impl_->in_handle) {
        midiInStop(impl_->in_handle);
        midiInReset(impl_->in_handle);
        for (size_t i = 0; i < kInputBufferCount; ++i)
            if (impl_->headers[i].dwFlags & MHDR_PREPARED)
                midiInUnprepareHeader(impl_->in_handle, &impl_->headers[i], sizeof(MIDIHDR));
        midiInClose(impl_->in_handle);
        impl_->in_handle = nullptr;
    }
    if (impl_->out_handle) {
        midiOutReset(impl_->out_handle);
        midiOutClose(impl_->out_handle);
        impl_->out_handle = nullptr;
    }
}

bool WinMmTransport::is_open() const {
    return impl_->in_handle != nullptr && impl_->out_handle != nullptr;
}

bool WinMmTransport::send_sysex(const std::vector<uint8_t>& frame) {
    if (!impl_->out_handle || frame.empty()) return false;
    std::vector<uint8_t> copy = frame;
    MIDIHDR hdr{};
    hdr.lpData = reinterpret_cast<LPSTR>(copy.data());
    hdr.dwBufferLength = static_cast<DWORD>(copy.size());
    if (midiOutPrepareHeader(impl_->out_handle, &hdr, sizeof(MIDIHDR)) != MMSYSERR_NOERROR)
        return false;
    const MMRESULT res = midiOutLongMsg(impl_->out_handle, &hdr, sizeof(MIDIHDR));
    for (int spin = 0; spin < 200 && (hdr.dwFlags & MHDR_DONE) == 0; ++spin) Sleep(1);
    midiOutUnprepareHeader(impl_->out_handle, &hdr, sizeof(MIDIHDR));
    return res == MMSYSERR_NOERROR;
}

bool WinMmTransport::receive_sysex(std::vector<uint8_t>& frame, uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    if (impl_->rx_queue.empty()) {
        impl_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                           [&] { return !impl_->rx_queue.empty() || impl_->closing; });
    }
    if (impl_->rx_queue.empty()) return false;
    frame = std::move(impl_->rx_queue.front());
    impl_->rx_queue.pop_front();
    return true;
}

} // namespace slate_editor
#elif defined(__linux__)
#include <alsa/asoundlib.h>
#include <poll.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace slate_editor {
namespace {

constexpr size_t kMaxSysExBytes = 4096u;
constexpr uint8_t kSysExStart = 0xF0u;
constexpr uint8_t kSysExEnd = 0xF7u;
constexpr uint8_t kRealtimeMin = 0xF8u;

bool contains_ci_linux(const std::string& haystack, const char* needle) {
    const size_t nlen = std::strlen(needle);
    if (nlen == 0 || haystack.size() < nlen) return false;
    for (size_t i = 0; i + nlen <= haystack.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < nlen; ++j) {
            char a = haystack[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

std::string alsa_hw_name(int card, int device, int subdevice) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "hw:%d,%d,%d", card, device, subdevice);
    return buf;
}

} // namespace

struct AlsaRawMidiTransport::Impl {
    snd_rawmidi_t* in_handle{nullptr};
    snd_rawmidi_t* out_handle{nullptr};
    std::mutex mutex;
    std::deque<std::vector<uint8_t>> rx_queue;
    std::vector<uint8_t> partial;
    bool in_sysex{false};
};

AlsaRawMidiTransport::AlsaRawMidiTransport() : impl_(new Impl()) {}

AlsaRawMidiTransport::~AlsaRawMidiTransport() {
    close();
    delete impl_;
}

std::vector<MidiEndpoint> AlsaRawMidiTransport::enumerate_candidates() {
    std::vector<MidiEndpoint> out;
    int card = -1;
    while (snd_card_next(&card) >= 0 && card >= 0) {
        char ctl_name[32];
        std::snprintf(ctl_name, sizeof(ctl_name), "hw:%d", card);
        snd_ctl_t* ctl = nullptr;
        if (snd_ctl_open(&ctl, ctl_name, 0) < 0) continue;
        int device = -1;
        while (snd_ctl_rawmidi_next_device(ctl, &device) >= 0 && device >= 0) {
            snd_rawmidi_info_t* info = nullptr;
            snd_rawmidi_info_alloca(&info);
            snd_rawmidi_info_set_device(info, static_cast<unsigned>(device));
            snd_rawmidi_info_set_stream(info, SND_RAWMIDI_STREAM_INPUT);
            if (snd_ctl_rawmidi_info(ctl, info) < 0) continue;
            const unsigned in_subs = snd_rawmidi_info_get_subdevices_count(info);
            snd_rawmidi_info_set_stream(info, SND_RAWMIDI_STREAM_OUTPUT);
            if (snd_ctl_rawmidi_info(ctl, info) < 0) continue;
            const unsigned out_subs = snd_rawmidi_info_get_subdevices_count(info);
            const unsigned count = std::min(in_subs, out_subs);
            const std::string dev_name = snd_rawmidi_info_get_name(info) ? snd_rawmidi_info_get_name(info) : "";
            for (unsigned sub = 0; sub < count; ++sub) {
                snd_rawmidi_info_set_subdevice(info, sub);
                if (snd_ctl_rawmidi_info(ctl, info) < 0) continue;
                const char* sub_name = snd_rawmidi_info_get_subdevice_name(info);
                const std::string label = (sub_name && *sub_name) ? std::string(sub_name) : dev_name;
                if (!contains_ci_linux(label, "slate") && !contains_ci_linux(dev_name, "slate"))
                    continue;
                MidiEndpoint ep;
                ep.in_name = alsa_hw_name(card, device, static_cast<int>(sub));
                ep.out_name = ep.in_name;
                ep.is_cable1_hint = (sub == 1u) || contains_ci_linux(label, "midiin2") ||
                                    contains_ci_linux(label, " 2");
                out.push_back(std::move(ep));
            }
        }
        snd_ctl_close(ctl);
    }
    std::stable_sort(out.begin(), out.end(), [](const MidiEndpoint& a, const MidiEndpoint& b) {
        return a.is_cable1_hint && !b.is_cable1_hint;
    });
    return out;
}

bool AlsaRawMidiTransport::open(const MidiEndpoint& endpoint) {
    close();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (snd_rawmidi_open(&impl_->in_handle, &impl_->out_handle, endpoint.in_name.c_str(), SND_RAWMIDI_NONBLOCK) < 0) {
        impl_->in_handle = nullptr;
        impl_->out_handle = nullptr;
        return false;
    }
    impl_->rx_queue.clear();
    impl_->partial.clear();
    impl_->in_sysex = false;
    return true;
}

void AlsaRawMidiTransport::close() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->in_handle) {
        snd_rawmidi_close(impl_->in_handle);
        impl_->in_handle = nullptr;
    }
    if (impl_->out_handle) {
        snd_rawmidi_close(impl_->out_handle);
        impl_->out_handle = nullptr;
    }
    impl_->rx_queue.clear();
    impl_->partial.clear();
    impl_->in_sysex = false;
}

bool AlsaRawMidiTransport::is_open() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->in_handle != nullptr && impl_->out_handle != nullptr;
}

bool AlsaRawMidiTransport::send_sysex(const std::vector<uint8_t>& frame) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->out_handle || frame.empty()) return false;
    size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (sent < frame.size()) {
        const ssize_t n = snd_rawmidi_write(impl_->out_handle, frame.data() + sent, frame.size() - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n == -EAGAIN) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            struct pollfd pfd{};
            if (snd_rawmidi_poll_descriptors(impl_->out_handle, &pfd, 1) > 0)
                ::poll(&pfd, 1, 10);
        } else {
            return false;
        }
    }
    snd_rawmidi_drain(impl_->out_handle);
    return true;
}

bool AlsaRawMidiTransport::receive_sysex(std::vector<uint8_t>& frame, uint32_t timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!impl_->rx_queue.empty()) {
                frame = std::move(impl_->rx_queue.front());
                impl_->rx_queue.pop_front();
                return true;
            }
            if (!impl_->in_handle) return false;
            uint8_t buf[256];
            for (;;) {
                const ssize_t n = snd_rawmidi_read(impl_->in_handle, buf, sizeof(buf));
                if (n <= 0) break;
                for (ssize_t i = 0; i < n; ++i) {
                    const uint8_t b = buf[i];
                    if (b >= kRealtimeMin) continue;
                    if (b == kSysExStart) {
                        impl_->partial.clear();
                        impl_->partial.push_back(b);
                        impl_->in_sysex = true;
                    } else if (impl_->in_sysex) {
                        if (b == kSysExEnd) {
                            impl_->partial.push_back(b);
                            impl_->rx_queue.push_back(impl_->partial);
                            impl_->partial.clear();
                            impl_->in_sysex = false;
                        } else if ((b & 0x80u) != 0u || impl_->partial.size() >= kMaxSysExBytes) {
                            impl_->partial.clear();
                            impl_->in_sysex = false;
                        } else {
                            impl_->partial.push_back(b);
                        }
                    }
                }
            }
            if (!impl_->rx_queue.empty()) {
                frame = std::move(impl_->rx_queue.front());
                impl_->rx_queue.pop_front();
                return true;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        struct pollfd pfd{};
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!impl_->in_handle || snd_rawmidi_poll_descriptors(impl_->in_handle, &pfd, 1) <= 0)
                return false;
        }
        ::poll(&pfd, 1, static_cast<int>(std::min<long long>(rem_ms, 20)));
    }
}

} // namespace slate_editor
#endif
