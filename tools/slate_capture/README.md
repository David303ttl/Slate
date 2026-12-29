# Slate Capture

| Item | Specification |
| --- | --- |
| Platform | Windows x64 and Linux VST3 instrument |
| Vendor | `David303ttl` |
| Capture | Slate USB Audio Class 2, 48 kHz stereo PCM16 (Windows kernel-streaming WaveRT pin; Linux ALSA PCM) |
| Output | Two mono float32 buses, 48 kHz real-time DAW processing |
| DAW audio device | Existing host device |
| Active capture | One instance per host session |
| Capture input | Event-driven notification buffer of 192 frames in two 96-frame packets (one event per 2 ms); `GETREADPACKET` supplies each packet's QPC capture time. The driver rejects smaller buffers; 480 and 1,024 frames are fallbacks. |
| Capture queue | Target and prefill: largest driver packet + DAW block + 24 resampler taps + 96-frame margin, capped at 4,096 frames (`targetFor`) |
| Read-only parameters | Connected, Buffer errors, Queue latency, Input latency, Largest input burst, Capture age (packet QPC capture time to DAW block), Capture age jitter (max − min over 1 s) |
| Editor | Connection status, stereo peaks, output gain, buffer errors |

- Silence while disconnected, at unsupported sample rates, during prefetch and during offline rendering.
- Automatic reconnect when the Slate capture endpoint returns.
- The input is held only while the host processes audio. It is released when the plug-in is deactivated or removed, when processing stops or renders offline, and 1 s after the last processed block.
- After a DAW stall the queue returns to its target at once. Each gap counts as one buffer error.
- Windows: a driver request is cancelled after 1 s without an answer, and closing the plug-in takes at most 2 s. If a driver never finishes a request, Windows can keep the closed DAW process alive until the device is unplugged or the PC restarts.
- Linux: the input opens without waiting for another program; a busy device is retried every second.
- Slate is identified by USB VID/PID and product name. No other device and no MIDI port is opened.
- The instrument event input does not send MIDI to Slate; route MIDI to Slate separately.

## Channel routing

Slate applies Output Mode, Timbre Level, Mute and Digital Master before sending USB Audio. Slate Capture maps USB left and right to its first and second mono output buses and applies its Output gain equally to both. It follows changes to Slate's mode and mute controls through the existing stream.

| Slate mode | Output A / Left | Output B / Right |
| --- | --- | --- |
| MIX | A + B | A + B |
| SPLIT | Timbre A | Timbre B |

## REAPER

1. Run `verify-capture`. Install the full `distr/Slate Capture.vst3` bundle in a single REAPER scan location, such as `%LOCALAPPDATA%\Programs\Common\VST3`. Move superseded copies outside the scan paths and rescan VST3 plug-ins, clearing the plug-in cache if the old effect classification persists.
2. Enable **USB Audio** on Slate and set the DAW audio device to **48 kHz**.
3. Add one **Slate Capture** instance and keep the track in real-time processing. Select **SPLIT** on Slate, enable both plug-in output buses in the host, and route each mono output to its own track for independent recording. Alternatively, record both channels on one stereo track and use **Mono (Left)** for A and **Mono (Right)** for B in two copies of the item. [REAPER User Guide](https://dlx.reaper.fm/userguide/html/)
4. Use the recorded audio for offline mixing, rendering or scoring. Live USB audio is acquired during real-time recording.

## Build

- Tools — CMake 3.25+, Git, MSVC x64 (Windows) or GCC + Ninja (Linux).
- Dependencies — pinned Steinberg VST3 SDK; Windows `setupapi`, `ksuser` and `avrt`, or Linux `libasound2-dev`.
- Build and tests — `.\tools\slate.ps1 verify-capture` (Windows: buffer and driver tests) or `./tools/slate.sh verify-capture` (Linux: buffer tests).
- REAPER check with a connected unit — `tools/qualify_sequencer_reaper.py --capture-release --output <dir>`.
- Output — `distr/Slate Capture.vst3`.
