/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "capture.h"
#include "usb_names.h"

#include <alsa/asoundlib.h>
#include <dirent.h>
#include <errno.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace slate_capture {
namespace {

constexpr unsigned slateVendorId = SLATE_USB_TEST_VID;
constexpr unsigned slateProductId = SLATE_USB_TEST_PID;
constexpr snd_pcm_uframes_t periodFrames = 192;
constexpr unsigned periodsPerBuffer = 2;

bool readTextFile(const std::string& path, std::string& out) {
    std::ifstream in(path);
    if (!in)
        return false;
    std::getline(in, out);
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return !out.empty();
}

bool readHexFile(const std::string& path, unsigned& out) {
    std::string text;
    if (!readTextFile(path, text))
        return false;
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 16);
    if (!end || *end != '\0')
        return false;
    out = static_cast<unsigned>(value);
    return true;
}

bool matchesSlateUsbCard(const std::string& cardDir) {
    std::string dir = cardDir + "/device";
    for (int depth = 0; depth < 4; ++depth) {
        unsigned vid = 0, pid = 0;
        if (readHexFile(dir + "/idVendor", vid) && readHexFile(dir + "/idProduct", pid)) {
            std::string product;
            return vid == slateVendorId && pid == slateProductId &&
                   readTextFile(dir + "/product", product) && product == SLATE_USB_PRODUCT_NAME;
        }
        dir += "/..";
    }
    return false;
}

std::vector<int> findSlateAudioCards() {
    std::vector<int> cards;
    DIR* dir = opendir("/sys/class/sound");
    if (!dir)
        return cards;
    while (dirent* entry = readdir(dir)) {
        if (std::strncmp(entry->d_name, "card", 4) != 0)
            continue;
        char* end = nullptr;
        const long index = std::strtol(entry->d_name + 4, &end, 10);
        if (!end || *end != '\0' || index < 0)
            continue;
        const std::string cardDir = std::string("/sys/class/sound/") + entry->d_name;
        if (matchesSlateUsbCard(cardDir))
            cards.push_back(static_cast<int>(index));
    }
    closedir(dir);
    std::sort(cards.begin(), cards.end());
    return cards;
}

class PcmHandle {
public:
    PcmHandle() = default;
    ~PcmHandle() { close(); }
    PcmHandle(const PcmHandle&) = delete;
    PcmHandle& operator=(const PcmHandle&) = delete;

    int open(int card) {
        char name[32];
        std::snprintf(name, sizeof(name), "hw:%d,0", card);
        return snd_pcm_open(&pcm_, name, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    }

    void close() {
        if (pcm_) {
            snd_pcm_drop(pcm_);
            snd_pcm_close(pcm_);
            pcm_ = nullptr;
        }
    }

    snd_pcm_t* get() const noexcept { return pcm_; }

private:
    snd_pcm_t* pcm_ = nullptr;
};

// A capture stream delivers nothing to poll for until it is started.
bool startCapture(snd_pcm_t* pcm) { return snd_pcm_prepare(pcm) == 0 && snd_pcm_start(pcm) == 0; }

} // namespace

void Capture::stop() {
    stream_->request(false);
    if (!worker_.joinable())
        return;
    stream_->stop();
    worker_.join();
}

void Stream::stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(stopMutex_);
        stopRequested_ = true;
    }
    stopCv_.notify_all();
}

void Stream::run() {
    while (!stopping(statePollMs)) {
        if (!requested()) {
            setStatus(Status::idle);
            continue;
        }
        openAndMonitor();
        pauseBeforeRetry();
    }
    setStatus(Status::idle);
}

void Stream::openAndMonitor() {
    const auto cards = findSlateAudioCards();
    if (cards.empty()) {
        setStatus(Status::waiting);
        return;
    }
    if (cards.size() > 1) {
        setStatus(Status::ambiguous);
        return;
    }

    PcmHandle pcm;
    if (const int opened = pcm.open(cards.front()); opened < 0) {
        setStatus(opened == -EBUSY ? Status::busy : Status::unavailable);
        return;
    }

    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    unsigned rate = sampleRateHz;
    snd_pcm_uframes_t period = periodFrames;
    snd_pcm_uframes_t bufferSize = periodFrames * periodsPerBuffer;
    if (snd_pcm_hw_params_any(pcm.get(), params) < 0 ||
        snd_pcm_hw_params_set_access(pcm.get(), params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0 ||
        snd_pcm_hw_params_set_format(pcm.get(), params, SND_PCM_FORMAT_S16_LE) < 0 ||
        snd_pcm_hw_params_set_channels(pcm.get(), params, channelCount) < 0 ||
        snd_pcm_hw_params_set_rate_near(pcm.get(), params, &rate, nullptr) < 0 ||
        rate != sampleRateHz ||
        snd_pcm_hw_params_set_period_size_near(pcm.get(), params, &period, nullptr) < 0 ||
        snd_pcm_hw_params_set_buffer_size_near(pcm.get(), params, &bufferSize) < 0 ||
        snd_pcm_hw_params(pcm.get(), params) < 0 ||
        !startCapture(pcm.get())) {
        setStatus(Status::unavailable);
        return;
    }

    std::vector<std::int16_t> samples(period * channelCount);
    inputLatency_.store(static_cast<float>(bufferSize) / static_cast<float>(sampleRateHz), std::memory_order_relaxed);
    largestBurst_.store(0, std::memory_order_relaxed);
    streamStart_.store(buffer_.writePosition(), std::memory_order_release);
    setStatus(Status::connected);

    auto lastInput = steadyMs();
    while (!stopping(0) && requested() && steadyMs() - lastInput < inputTimeoutMs) {
        const int ready = snd_pcm_wait(pcm.get(), static_cast<int>(statePollMs));
        const snd_pcm_sframes_t read = ready > 0 ? snd_pcm_readi(pcm.get(), samples.data(), period) : ready;
        if (read > 0) {
            lastInput = steadyMs();
            const auto frames = static_cast<std::size_t>(read);
            buffer_.push(samples.data(), frames);
            buffer_.anchor(buffer_.writePosition(), now());
            buffer_.observePacket(frames);
            const auto prevMax = largestBurst_.load(std::memory_order_relaxed);
            if (frames > prevMax)
                largestBurst_.store(static_cast<std::uint32_t>(frames), std::memory_order_relaxed);
        } else if (read == -EPIPE) {
            buffer_.countError();
            if (!startCapture(pcm.get()))
                break;
        } else if (read != 0 && read != -EAGAIN && read != -EINTR) {
            break;
        }
    }

    streamStart_.store(CaptureBuffer::disconnected, std::memory_order_release);
    setStatus(Status::waiting);
}

} // namespace slate_capture
