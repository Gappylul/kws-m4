#include "dwt_profiler.hpp"
#include "mel_frontend.hpp"
#include "stm32f401xe.h"
#include "uart_audio.hpp"
#include <array>
#include <cstdint>

namespace {
MelFrontend g_mel;
} // namespace

extern "C" void USART2_IRQHandler() {
    UartAudio::on_irq();
}

int main() {
    UartAudio::init();
    DwtProfiler::init();

    GPIOA->MODER &= ~GPIO_MODER_MODER5_Msk;
    GPIOA->MODER |=  (1U << GPIO_MODER_MODER5_Pos);

    if (!g_mel.init()) {
        while (true) {}
    }

    std::array<int8_t, UartAudio::kHopSamples> hop{};
    std::array<int8_t, MelFrontend::kNumMels> mel_frame{};
    uint32_t stat_div = 0U;
    uint32_t max_cycles = 0U;

    while (true) {
        if (!UartAudio::poll_frame(hop)) {
            continue;
        }

        const uint32_t t0 = DwtProfiler::now();
        g_mel.process_hop(hop, mel_frame);
        const uint32_t cycles = DwtProfiler::now() - t0;
        if (cycles > max_cycles) {
            max_cycles = cycles;
        }

        int32_t speech_band_sum = 0;
        for (std::size_t m = 1U; m <= 10U; ++m) {
            speech_band_sum += mel_frame[m];
        }
        if (speech_band_sum > -450) {
            GPIOA->BSRR = GPIO_BSRR_BS5;
        } else {
            GPIOA->BSRR = GPIO_BSRR_BR5;
        }

        UartAudio::send_mel_frame(mel_frame);

        if (++stat_div >= 50U) { // Every 500 ms
            stat_div = 0U;
            UartAudio::send_stats_packet(max_cycles,
                                         UartAudio::valid_frames(),
                                         UartAudio::dropped_bytes());
            max_cycles = 0U;
        }
    }
}