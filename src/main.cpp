#include "dwt_profiler.hpp"
#include "kws_classifier.hpp"
#include "mel_frontend.hpp"
#include "stm32f401xe.h"
#include "uart_audio.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace {

constexpr std::size_t kContextFrames = 48U;
constexpr int32_t kSpeechFrameThresh = -500; // Separates speech from room/reverb tail
constexpr uint32_t kMinActiveHops    = 10U;  // >= 100 ms speech (blocks 70-90 ms tail ghosts)
constexpr uint32_t kMaxActiveHops    = 45U;  // <= 450 ms max word length
constexpr uint32_t kEndSilenceHops   = 3U;   // 30 ms pause marks end of spoken word
constexpr uint32_t kCooldownHops     = 45U;  // 450 ms refractory lockout between words
constexpr int32_t kMinScore          = 26;
constexpr int32_t kMinMargin         = 18;

MelFrontend g_mel;
KwsClassifier g_classifier;
std::array<std::array<int8_t, MelFrontend::kNumMels>, kContextFrames> g_mel_ring{};
std::array<int8_t, kws_model::kInputSize> g_nn_input{};

} // namespace

extern "C" void USART2_IRQHandler() {
    UartAudio::on_irq();
}

int main() {
    UartAudio::init();
    DwtProfiler::init();

    GPIOA->MODER &= ~GPIO_MODER_MODER5_Msk;
    GPIOA->MODER |=  (1U << GPIO_MODER_MODER5_Pos);

    for (auto& frame : g_mel_ring) {
        frame.fill(-128);
    }

    if (!g_mel.init()) {
        while (true) {}
    }

    UartAudio::write_str("\r\n[kws-m4] Ready (endpoint-aligned CMSIS-NN inference)\r\n");

    std::array<int8_t, UartAudio::kHopSamples> hop{};
    std::array<int8_t, MelFrontend::kNumMels> mel_frame{};
    std::array<int8_t, kws_model::kNumClasses> logits{};

    std::size_t ring_head = 0U;
    uint32_t active_hops = 0U;
    uint32_t silence_hops = 0U;
    uint32_t cooldown = 0U;
    uint32_t led_hold = 0U;
    uint32_t stat_div = 0U;
    uint32_t max_dsp_cycles = 0U;
    uint32_t last_dsp_cycles = 0U;
    bool wait_for_silence = false;

    while (true) {
        if (!UartAudio::poll_frame(hop)) {
            continue;
        }

        const uint32_t t0 = DwtProfiler::now();
        g_mel.process_hop(hop, mel_frame);
        last_dsp_cycles = DwtProfiler::now() - t0;
        if (last_dsp_cycles > max_dsp_cycles) {
            max_dsp_cycles = last_dsp_cycles;
        }

        int32_t speech_sum = 0;
        for (std::size_t m = 1U; m <= 10U; ++m) {
            speech_sum += mel_frame[m];
        }

        // Record mode: stream 16-band Log-Mel frames & cycle stats to record_keywords.py
        if (UartAudio::is_record_mode()) {
            GPIOA->BSRR = (speech_sum > kSpeechFrameThresh) ? GPIO_BSRR_BS5 : GPIO_BSRR_BR5;
            UartAudio::send_mel_frame(mel_frame);
            if (++stat_div >= 50U) {
                stat_div = 0U;
                UartAudio::send_stats_packet(max_dsp_cycles,
                                             UartAudio::valid_frames(),
                                             UartAudio::dropped_bytes());
                max_dsp_cycles = 0U;
            }
            continue;
        }

        // Inference mode
        if (cooldown > 0U) {
            --cooldown;
        }
        if (led_hold > 0U && --led_hold == 0U) {
            GPIOA->BSRR = GPIO_BSRR_BR5;
        }

        g_mel_ring[ring_head] = mel_frame;
        ring_head = (ring_head + 1U) % kContextFrames;

        const bool is_voiced = (speech_sum > kSpeechFrameThresh);

        // Do not start tracking a new word until the previous utterance finishes decaying
        if (wait_for_silence) {
            if (!is_voiced) {
                if (++silence_hops >= kEndSilenceHops) {
                    wait_for_silence = false;
                    silence_hops = 0U;
                }
            } else {
                silence_hops = 0U;
            }
            continue;
        }

        if (cooldown > 0U) {
            continue;
        }

        if (is_voiced) {
            ++active_hops;
            silence_hops = 0U;
        } else if (active_hops > 0U) {
            ++silence_hops;
        }

        // Wait until an utterance of >= 100 ms ends (30 ms silence) or reaches 450 ms
        const bool word_finished = (active_hops >= kMinActiveHops && silence_hops >= kEndSilenceHops);
        const bool word_maxed    = (active_hops >= kMaxActiveHops);

        if (!word_finished && !word_maxed) {
            if (!is_voiced && silence_hops >= kEndSilenceHops) {
                active_hops = 0U; // Discard short transient (< 100 ms)
            }
            continue;
        }

        const uint32_t spoken_ms = active_hops * 10U;
        active_hops = 0U;
        silence_hops = 0U;
        wait_for_silence = true;
        cooldown = kCooldownHops;

        // Flatten rolling 48x16 Mel ring chronologically into 768-element tensor
        std::size_t dst = 0U;
        for (std::size_t f = 0U; f < kContextFrames; ++f) {
            const auto& row = g_mel_ring[(ring_head + f) % kContextFrames];
            for (std::size_t m = 0U; m < MelFrontend::kNumMels; ++m) {
                g_nn_input[dst++] = row[m];
            }
        }

        const uint32_t t_nn0 = DwtProfiler::now();
        if (!g_classifier.predict(g_nn_input, logits)) {
            continue;
        }
        const uint32_t nn_cycles = DwtProfiler::now() - t_nn0;

        std::size_t best_idx = 0U;
        int32_t best_score = -128;
        int32_t second_score = -128;
        for (std::size_t c = 0U; c < kws_model::kNumClasses; ++c) {
            const int32_t s = logits[c];
            if (s > best_score) {
                second_score = best_score;
                best_score = s;
                best_idx = c;
            } else if (s > second_score) {
                second_score = s;
            }
        }

        const int32_t margin = best_score - second_score;
        if (best_idx != 0U && best_score >= kMinScore && margin >= kMinMargin) {
            led_hold = 25U;
            GPIOA->BSRR = GPIO_BSRR_BS5;

            UartAudio::write_str("DETECT: ");
            UartAudio::write_str(kws_model::kClassNames[best_idx]);
            UartAudio::write_str(" (score=");
            UartAudio::write_int(best_score);
            UartAudio::write_str(", margin=");
            UartAudio::write_int(margin);
            UartAudio::write_str(", ");
            UartAudio::write_int(static_cast<int32_t>(spoken_ms));
            UartAudio::write_str("ms) | DSP=");
            UartAudio::write_int(static_cast<int32_t>(last_dsp_cycles));
            UartAudio::write_str(" cyc, NN=");
            UartAudio::write_int(static_cast<int32_t>(nn_cycles));
            UartAudio::write_str(" cyc\r\n");
        }
    }
}