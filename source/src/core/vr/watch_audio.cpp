// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/watch_audio.h"

#include <type_traits>

namespace VR::WatchAudio {
namespace {
constexpr auto LateStartNs = 60'000'000;
constexpr float WhisperGain = 0.5665164f; // +2 dB over the original 0.45 mix

// Balance the click against the longer brass resonance. Preserve the difference
// between the two strikes of each case.
constexpr float StrikeGain(Sound sound) {
    switch (sound) {
    case Sound::Brass: return 0.91f;
    case Sound::Surgical: return 1.02f;
    default: return 1.20f;
    }
}

// Use the actual listening time for variety without touching the game's RNG.
std::uint32_t Roll(std::int64_t now) {
    auto x = static_cast<std::uint32_t>(now);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}
} // namespace

SeqLock<Cue> Clock::channel_;

void Clock::Reset() {
    if (cue_.tick_ns) {
        channel_.Store({});
    }
    since_ = 0;
    cue_ = {};
    rolled_ = false;
}

// Reuse the two preloaded brass strikes. The catch is at arm's length,
// so centre it instead of playing into the ear like a close-up tick.
void Clock::Latch(std::int64_t now, bool closed) {
    Stop();
    Cue hit{};
    hit.ns = hit.tick_ns = now;
    hit.sound = Sound::Brass;
    hit.level = 0.8f;
    hit.tock = closed;
    hit.latch = true;
    channel_.Store(hit);
}

void Clock::Step(float level, std::int64_t now, GripOffset grip, int glove, int insight,
                 bool muffled) {
    constexpr float Start = (Exit - Enter) / (Exit - Full);
    if (!std::isfinite(level) || level == 0) {
        Stop();
        return;
    }
    if (since_ && ((level < 0) != (cue_.level < 0) || glove != glove_ ||
                   now - cue_.ns >= StaleNs)) {
        Stop();
    }
    if (!cue_.tick_ns) {
        // Stay inside 18 cm and within 3 cm of the initial grip for 120 ms.
        // Measure relative to the head so walking doesn't prevent listening.
        if (std::abs(level) < Start) {
            Stop();
            return;
        }
        const float dx = grip.x - anchor_.x, dy = grip.y - anchor_.y, dz = grip.z - anchor_.z;
        if (!since_ || dx * dx + dy * dy + dz * dz > 0.03f * 0.03f) {
            anchor_ = grip;
            since_ = now;
            glove_ = glove;
            cue_.sound = ForGlove(glove);
        }
    }
    cue_.ns = now;
    cue_.level = level;
    if (now - since_ < 120'000'000) return;

    bool publish = false;
    if (now >= next_) {
        cue_.tick_ns = now;
        cue_.tock = tock_;
        cue_.muffled = muffled;
        // Absorb frame rounding but never catch up in bursts after a pause.
        const auto base = now - next_ < 40'000'000 ? next_ : now;
        next_ = base + (tock_ ? 511'000'000 : 489'000'000);
        tock_ = !tock_;
        publish = true;
    }

    // One chance per listen. Keep the cooldown through tracking loss and outfit changes.
    if (!rolled_ && now - since_ >= 2'500'000'000) {
        rolled_ = true;
        const unsigned chance = WhisperChance(insight);
        if (chance && now >= cooldown_ && std::abs(level) >= Start) {
            const auto roll = Roll(now);
            if (roll % 100 < chance) {
                cue_.take = (roll / 100) % 3;
                cue_.whisper_ns = now;
                cooldown_ = now + 60'000'000'000;
            }
        }
    }
    if (cue_.whisper_ns) {
        // A live whisper needs fresh proximity and enough Insight to remain audible.
        if (!WhisperChance(insight) || now - cue_.whisper_ns >= 3'000'000'000) {
            cue_.whisper_ns = 0;
        }
        publish = true;
    }
    if (publish) {
        // Smooth both ends of the fade only when audio needs a new level.
        const float t = std::min(std::abs(level), 1.0f);
        cue_.level = std::copysign(t * t * (3.0f - 2.0f * t), level);
        channel_.Store(cue_);
    }
}

Mixer::Mixer(std::span<const char> bank) : bank_(bank), seen_(Clock::channel_.Count()) {
    if (bank.size() != BankBytes) return;
    // The six strikes occupy fixed slots. Over half a slot can be padding.
    // Trim once at port startup. Keep the first zero for the final interpolated frame.
    static_assert(StrikeBytes % 2 == 0 && StrikeBytes <= UINT16_MAX);
    for (std::size_t i = 0; i < StrikeCount; ++i) {
        const auto pcm = bank.subspan(i * StrikeBytes, StrikeBytes);
        auto end = pcm.size();
        while (end && pcm[end - 1] == 0 && pcm[end - 2] == 0) end -= 2;
        strike_bytes_[i] = static_cast<std::uint16_t>(std::min(end + 2, StrikeBytes));
    }
}

void Mixer::MixActive(void* out, std::size_t frames, unsigned channels, unsigned rate, bool floats,
                      std::int64_t now, std::uint64_t count) {
    if (count != seen_) {
        Cue next{};
        // A frame published just after the buffer sampled its clock waits one buffer.
        if (Clock::channel_.Load(next, 2) && next.ns <= now) {
            seen_ = count;
            if (bank_.size() != BankBytes) return;
            if (next.tick_ns && next.tick_ns != cue_.tick_ns) {
                const auto index = 2 * static_cast<unsigned>(next.sound) + next.tock;
                // Drop late starts after a stall. Keep their timestamps for deduplication
                // when a live whisper publishes more frames carrying the same strike.
                const auto pcm = now - next.tick_ns > LateStartNs
                                     ? std::span<const char>{}
                                     : bank_.subspan(index * StrikeBytes, strike_bytes_[index]);
                const float gain = StrikeGain(next.sound) * (next.muffled ? 0.55f : 1.0f);
                tick_ = {pcm, 0, gain * std::abs(next.level)};
            }
            whisper_gain_ = WhisperGain * std::abs(next.level);
            if (next.whisper_ns && next.whisper_ns != cue_.whisper_ns) {
                const auto offset = StrikeCount * StrikeBytes + next.take * WhisperBytes;
                const auto pcm = now - next.whisper_ns > LateStartNs
                                     ? std::span<const char>{}
                                     : bank_.subspan(offset, WhisperBytes);
                whisper_ = {pcm, 0, whisper_gain_};
            }
            cue_ = next;
        }
        if (!cue_.Active(now)) return;
    }
    if (!out || !frames || !rate || (channels != 1 && channels != 2 && channels != 8)) return;
    const auto mix = [&](auto* samples) {
        if (now - cue_.tick_ns < StaleNs) Play(tick_, samples, frames, channels, rate, tick_.gain);
        if (cue_.whisper_ns) Play(whisper_, samples, frames, channels, rate, whisper_gain_);
    };
    if (floats) mix(static_cast<float*>(out));
    else mix(static_cast<std::int16_t*>(out));
}

// Main port only. Interpolate the whisper gain over the next buffer (at most
// 10 ms) so XR pose updates do not put steps in the waveform. The short metal
// strikes keep their onset level. Losing the pose or leaving ear range mutes both.
template <class T>
void Mixer::Play(Voice& voice, T* out, std::size_t frames, unsigned channels, unsigned rate,
                 float target) {
    const auto count = voice.pcm.size() / 2;
    if (voice.position >= count) return;
    const auto* data = reinterpret_cast<const unsigned char*>(voice.pcm.data());
    // Stay in S16 units for integer ports, including interpolation and gain.
    const auto sample = [data](std::size_t i) {
        const auto* p = data + 2 * i;
        const auto raw = static_cast<std::int16_t>(p[0] | (p[1] << 8));
        if constexpr (std::is_same_v<T, float>) {
            return raw / 32768.0f;
        } else {
            return static_cast<float>(raw);
        }
    };
    const auto add = [](T& dst, float value) {
        if constexpr (std::is_same_v<T, float>) {
            dst = std::clamp(dst + value, -1.0f, 1.0f);
        } else {
            dst = static_cast<T>(std::clamp(std::round(dst + value), -32768.0f, 32767.0f));
        }
    };
    // Same constant-power pan as the other item sounds at +/-0.86.
    constexpr float NearEar = 0.9643651f, FarEar = 0.2645751f;
    constexpr float Centre = 0.707107f;
    const float left = channels == 1 ? 1.0f : cue_.latch ? Centre : (cue_.level < 0 ? NearEar : FarEar);
    const float right = cue_.latch ? Centre : (cue_.level < 0 ? FarEar : NearEar);
    const auto ramp = std::min<std::size_t>(frames, std::max(1u, rate / 100));
    const float initial = voice.gain;
    const float delta = (target - initial) / static_cast<float>(ramp);
    const auto volume = [=](std::size_t i) {
        return i < ramp ? initial + delta * static_cast<float>(i) : target;
    };
    const auto emit = [&](std::size_t i, float value) {
        add(out[i * channels], value * left);
        if (channels > 1) add(out[i * channels + 1], value * right);
    };

    // The main port runs at twice the bank rate. Each pair is the source
    // sample and its midpoint with the next. Keep phase across odd buffers.
    const auto start = static_cast<std::size_t>(voice.position * 2);
    if (rate == 48000 && voice.position * 2 == start) {
        const auto n = std::min(frames, count * 2 - start);
        std::size_t i = 0, a = start / 2;
        if (start & 1) {
            const float midpoint = 0.5f * (sample(a) + sample(std::min(a + 1, count - 1)));
            emit(i, midpoint * initial);
            ++a;
            ++i;
        }
        const auto pairs = i < n ? std::min((n - i) / 2, count - 1 - a) : 0;
        const auto mix_pairs = [&](auto gain) {
            // Eight 48 kHz frames per block. Keep the two front channels contiguous
            // so the compiler can vectorize the pan, rounding and saturation together.
            std::size_t k = 0;
            if (channels > 1) {
                constexpr std::size_t Block = 4;
                constexpr std::size_t Frames = 2 * Block;
                for (; k + Block <= pairs; k += Block) {
                    const auto j = i + 2 * k;
                    std::array<float, Frames> mono;
                    for (std::size_t lane = 0; lane < Block; ++lane) {
                        const float first = sample(a + k + lane);
                        const float next = sample(a + k + lane + 1);
                        mono[2 * lane] = first * gain(j + 2 * lane);
                        mono[2 * lane + 1] = 0.5f * (first + next) * gain(j + 2 * lane + 1);
                    }
                    std::array<T, 2 * Frames> fronts;
                    if (channels == 2) {
                        std::copy_n(out + 2 * j, fronts.size(), fronts.begin());
                    } else {
                        for (std::size_t f = 0; f < Frames; ++f) {
                            fronts[2 * f] = out[8 * (j + f)];
                            fronts[2 * f + 1] = out[8 * (j + f) + 1];
                        }
                    }
                    for (std::size_t f = 0; f < Frames; ++f) {
                        add(fronts[2 * f], mono[f] * left);
                        add(fronts[2 * f + 1], mono[f] * right);
                    }
                    if (channels == 2) {
                        std::copy(fronts.begin(), fronts.end(), out + 2 * j);
                    } else {
                        for (std::size_t f = 0; f < Frames; ++f) {
                            out[8 * (j + f)] = fronts[2 * f];
                            out[8 * (j + f) + 1] = fronts[2 * f + 1];
                        }
                    }
                }
            }
            // Mono and up to three remaining pairs.
            if (k == pairs) return;
            float first = sample(a + k);
            for (; k < pairs; ++k) {
                const auto j = i + 2 * k;
                const float next = sample(a + k + 1);
                emit(j, first * gain(j));
                emit(j + 1, 0.5f * (first + next) * gain(j + 1));
                first = next;
            }
        };
        // Ticks and stationary whispers need no per-frame volume calculation.
        if (initial == target) {
            mix_pairs([target](std::size_t) { return target; });
        } else {
            mix_pairs(volume);
        }
        i += pairs * 2;
        a += pairs;
        // A single leftover frame, or both halves of the final sample.
        if (i < n) {
            const float last = sample(a);
            emit(i, last * volume(i));
            if (i + 1 < n) emit(i + 1, last * volume(i + 1));
        }
        voice.position += 0.5 * n;
    } else {
        const double step = 24000.0 / rate;
        for (std::size_t i = 0; i < frames && voice.position < count; ++i) {
            const auto a = static_cast<std::size_t>(voice.position);
            const auto b = std::min(a + 1, count - 1);
            const float f = static_cast<float>(voice.position - a);
            const float first = sample(a);
            emit(i, (first + f * (sample(b) - first)) * volume(i));
            voice.position += step;
        }
    }
    voice.gain = target;
}
} // namespace VR::WatchAudio
