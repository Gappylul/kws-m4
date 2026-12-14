#pragma once

#include "arm_math_types.h"
#include "dsp/complex_math_functions.h"
#include "dsp/transform_functions.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

class MelFrontend {
public:
    static constexpr uint32_t kSampleRateHz = 16000U;
    static constexpr std::size_t kHopSize   = 160U; // 10 ms stride
    static constexpr std::size_t kWinSize   = 320U; // 20 ms analysis window
    static constexpr std::size_t kFftSize   = 512U; // Zero-padded power-of-two FFT
    static constexpr std::size_t kNumBins   = (kFftSize / 2U) + 1U; // 257 bins (0..8 kHz)
    static constexpr std::size_t kNumMels   = 16U;
    static constexpr float kMinFreqHz       = 300.0f;
    static constexpr float kMaxFreqHz       = 7600.0f;

    bool init() noexcept {
        if (arm_rfft_fast_init_f32(&rfft_, kFftSize) != ARM_MATH_SUCCESS) {
            return false;
        }

        constexpr float kTwoPi = 6.28318530717958647692f;
        for (std::size_t n = 0U; n < kWinSize; ++n) {
            const float phase = (kTwoPi * static_cast<float>(n)) / static_cast<float>(kWinSize - 1U);
            window_[n] = 0.5f * (1.0f - std::cos(phase));
        }

        const float mel_min = hz_to_mel(kMinFreqHz);
        const float mel_max = hz_to_mel(kMaxFreqHz);
        std::array<float, kNumMels + 2U> bin_edges{};
        for (std::size_t i = 0U; i < bin_edges.size(); ++i) {
            const float frac = static_cast<float>(i) / static_cast<float>(kNumMels + 1U);
            const float hz = mel_to_hz(mel_min + frac * (mel_max - mel_min));
            bin_edges[i] = (hz * static_cast<float>(kFftSize)) / static_cast<float>(kSampleRateHz);
        }

        // Precompute sparse triangular Mel filter weights
        for (std::size_t m = 0U; m < kNumMels; ++m) {
            const float left   = bin_edges[m];
            const float center = bin_edges[m + 1U];
            const float right  = bin_edges[m + 2U];
            const float area_norm = 2.0f / std::max(1.0f, right - left);

            const std::size_t b_start = static_cast<std::size_t>(std::max(1.0f, std::floor(left)));
            const std::size_t b_end   = std::min<std::size_t>(kNumBins - 1U,
                                                              static_cast<std::size_t>(std::ceil(right)));

            filters_[m].start_bin = static_cast<uint16_t>(b_start);
            std::size_t count = 0U;

            for (std::size_t b = b_start; b <= b_end && count < kMaxFilterTaps; ++b) {
                const float bf = static_cast<float>(b);
                float w = 0.0f;
                if (bf >= left && bf <= center && center > left) {
                    w = (bf - left) / (center - left);
                } else if (bf > center && bf <= right && right > center) {
                    w = (right - bf) / (right - center);
                }
                if (w > 0.0f) {
                    filters_[m].weights[count++] = w * area_norm;
                }
            }
            filters_[m].count = static_cast<uint16_t>(count);
        }

        return true;
    }

    void process_hop(const std::array<int8_t, kHopSize>& hop,
                     std::array<int8_t, kNumMels>& mel_out) noexcept {
        constexpr float kInv128 = 1.0f / 128.0f;
        for (std::size_t i = 0U; i < kHopSize; ++i) {
            raw_frame_[i]            = static_cast<float>(prev_hop_[i]) * kInv128;
            raw_frame_[kHopSize + i] = static_cast<float>(hop[i]) * kInv128;
        }
        prev_hop_ = hop;

        arm_mult_f32(raw_frame_.data(), window_.data(), fft_in_.data(), kWinSize);
        std::fill(fft_in_.begin() + kWinSize, fft_in_.end(), 0.0f);

        arm_rfft_fast_f32(&rfft_, fft_in_.data(), fft_out_.data(), 0);

        mag_[0] = std::fabs(fft_out_[0]);
        mag_[kNumBins - 1U] = std::fabs(fft_out_[1]);
        arm_cmplx_mag_f32(fft_out_.data() + 2U, mag_.data() + 1U, (kFftSize / 2U) - 1U);

        for (std::size_t m = 0U; m < kNumMels; ++m) {
            const auto& f = filters_[m];
            float energy = 1e-6f;
            for (std::size_t k = 0U; k < f.count; ++k) {
                const float mag = mag_[f.start_bin + k];
                energy += (mag * mag) * f.weights[k];
            }

            const float log_e = std::log(energy); // Typical range: [-11.0f, +3.0f]
            const float scaled = ((log_e + 11.0f) * (255.0f / 14.0f)) - 128.0f;
            const int32_t q = static_cast<int32_t>(std::lround(scaled));
            mel_out[m] = static_cast<int8_t>(std::clamp<int32_t>(q, -128, 127));
        }
    }

private:
    static constexpr std::size_t kMaxFilterTaps = 48U;

    struct MelFilter {
        uint16_t start_bin{0U};
        uint16_t count{0U};
        std::array<float, kMaxFilterTaps> weights{};
    };

    static float hz_to_mel(float hz) noexcept {
        return 2595.0f * std::log10(1.0f + (hz / 700.0f));
    }

    static float mel_to_hz(float mel) noexcept {
        return 700.0f * (std::pow(10.0f, mel / 2595.0f) - 1.0f);
    }

    arm_rfft_fast_instance_f32 rfft_{};
    std::array<int8_t, kHopSize> prev_hop_{};
    std::array<float, kWinSize> raw_frame_{};
    std::array<float, kWinSize> window_{};
    std::array<float, kFftSize> fft_in_{};
    std::array<float, kFftSize> fft_out_{};
    std::array<float, kNumBins> mag_{};
    std::array<MelFilter, kNumMels> filters_{};
};