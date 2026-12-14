#include "stm32f401xe.h"
#include "uart_audio.hpp"
#include <array>
#include <cstdint>

extern "C" void USART2_IRQHandler() {
    UartAudio::on_irq();
}

int main() {
    UartAudio::init();

    GPIOA->MODER &= ~GPIO_MODER_MODER5_Msk;
    GPIOA->MODER |=  (1U << GPIO_MODER_MODER5_Pos);

    UartAudio::write_str("\r\n[kws-m4] UART audio receiver @ 460800 baud ready\r\n");

    std::array<int8_t, UartAudio::kHopSamples> hop{};
    uint32_t report_div = 0U;
    int32_t peak_hold = 0U;

    while (true) {
        if (!UartAudio::poll_frame(hop)) {
            continue;
        }

        int32_t frame_peak = 0;
        for (int8_t s : hop) {
            const int32_t mag = (s < 0) ? -static_cast<int32_t>(s) : static_cast<int32_t>(s);
            if (mag > frame_peak) {
                frame_peak = mag;
            }
        }

        if (frame_peak >= 18) {
            GPIOA->BSRR = GPIO_BSRR_BS5;
        } else {
            GPIOA->BSRR = GPIO_BSRR_BR5;
        }

        if (++report_div >= 25U) {
            report_div = 0U;
            UartAudio::write_str("frames=");
            UartAudio::write_int(static_cast<int32_t>(UartAudio::valid_frames()));
            UartAudio::write_str(" peak=");
            UartAudio::write_int(peak_hold);
            UartAudio::write_str(" bad_csum=");
            UartAudio::write_int(static_cast<int32_t>(UartAudio::bad_checksums()));
            UartAudio::write_str(" drop=");
            UartAudio::write_int(static_cast<int32_t>(UartAudio::dropped_bytes()));
            UartAudio::write_str("\r\n");
            peak_hold = 0;
        }
    }
}