/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "capture.h"

#include <alsa/asoundlib.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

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
constexpr char lockFilePath[] = "/tmp/slate-capture-usb-audio.lock";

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
        if (readHexFile(dir + "/idVendor", vid) && readHexFile(dir + "/idProduct", pid))
            return vid == slateVendorId && pid == slateProductId;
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

class InstanceLock {
public:
    InstanceLock() : fd_(::open(lockFilePath, O_CREAT | O_RDWR, 0666)) {
        if (fd_ >= 0 && ::flock(fd_, LOCK_EX | LOCK_NB) == 0) {
            locked_ = true;
        } else if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }
    ~InstanceLock() {
        if (fd_ >= 0) {
            ::flock(fd_, LOCK_UN);
            ::close(fd_);
        }
    }
    InstanceLock(const InstanceLock&) = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;
    bool acquired() const noexcept { return locked_; }

private:
    int fd_ = -1;
    bool locked_ = false;
};

class PcmHandle {
public:
    PcmHandle() = default;
    ~PcmHandle() { close(); }
    PcmHandle(const PcmHandle&) = delete;
    PcmHandle& operator=(const PcmHandle&) = delete;

    bool open(int card) {
        char name[32];
        std::snprintf(name, sizeof(name), "hw:%d,0", card);
        return snd_pcm_open(&pcm_, name, SND_PCM_STREAM_CAPTURE, 0) == 0;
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

} // namespace

void Capture::start() {
    if (worker_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(stopMutex_);
        stopRequested_ = false;
    }
    worker_ = std::thread([this] { run(); });
}

void Capture::stop() {
    if (!worker_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(stopMutex_);
        stopRequested_ = true;
    }
    stopCv_.notify_all();
    worker_.join();
}

void Capture::run() {
    while (!stopping(0)) {
        if (!requested()) {
            status_.store(Status::idle, std::memory_order_relaxed);
            streamStart_.store(CaptureBuffer::disconnected, std::memory_order_release);
            if (stopping(statePollMs))
                break;
            continue;
        }
        openAndMonitor();
        if (stopping(retryMs))
            break;
    }
    status_.store(Status::idle, std::memory_order_relaxed);
    streamStart_.store(CaptureBuffer::disconnected, std::memory_order_release);
}

void Capture::openAndMonitor() {
    const auto cards = findSlateAudioCards();
    if (cards.empty()) {
        status_.store(Status::waiting, std::memory_order_relaxed);
        return;
    }
    if (cards.size() > 1) {
        status_.store(Status::ambiguous, std::memory_order_relaxed);
        return;
    }

    InstanceLock instanceLock;
    if (!instanceLock.acquired()) {
        status_.store(Status::busy, std::memory_order_relaxed);
        return;
    }

    PcmHandle pcm;
    if (!pcm.open(cards.front())) {
        status_.store(Status::unavailable, std::memory_order_relaxed);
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
        snd_pcm_prepare(pcm.get()) < 0) {
        status_.store(Status::unavailable, std::memory_order_relaxed);
        return;
    }

    std::vector<std::int16_t> samples(period * channelCount);
    inputLatency_.store(static_cast<float>(bufferSize) / static_cast<float>(sampleRateHz), std::memory_order_relaxed);
    largestBurst_.store(0, std::memory_order_relaxed);
    streamStart_.store(buffer_.writePosition(), std::memory_order_release);
    status_.store(Status::connected, std::memory_order_relaxed);

    while (!stopping(0) && requested()) {
        const snd_pcm_sframes_t read = snd_pcm_readi(pcm.get(), samples.data(), period);
        if (read > 0) {
            const auto frames = static_cast<std::size_t>(read);
            if (consuming_.load(std::memory_order_acquire)) {
                buffer_.push(samples.data(), frames);
                buffer_.anchor(buffer_.writePosition(), now());
                buffer_.observePacket(frames);
                const auto prevMax = largestBurst_.load(std::memory_order_relaxed);
                if (frames > prevMax)
                    largestBurst_.store(static_cast<std::uint32_t>(frames), std::memory_order_relaxed);
            }
        } else if (read == -EPIPE) {
            buffer_.countError();
            if (snd_pcm_prepare(pcm.get()) < 0)
                break;
        } else if (read == -EINTR) {
            continue;
        } else {
            break;
        }
    }

    streamStart_.store(CaptureBuffer::disconnected, std::memory_order_release);
    status_.store(Status::waiting, std::memory_order_relaxed);
}

} // namespace slate_capture
