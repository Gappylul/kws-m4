#pragma once

#include "spsc_ring_buffer.hpp"
#include "stm32f401xe.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

class UartAudio {
public:
    static constexpr uint32_t kSampleRateHz  = 16000U;
    static constexpr std::size_t kHopSamples = 160U; // 10 ms @ 16 kHz
    static constexpr uint8_t kSync0          = 0xAAU;
    static constexpr uint8_t kSync1          = 0x55U;

    static void init() noexcept {
        RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
        RCC->APB1ENR |= RCC_APB1ENR_USART2EN;
        (void)RCC->APB1ENR;

        GPIOA->MODER &= ~(GPIO_MODER_MODER2_Msk | GPIO_MODER_MODER3_Msk);
        GPIOA->MODER |=  (2U << GPIO_MODER_MODER2_Pos) | (2U << GPIO_MODER_MODER3_Pos);

        GPIOA->AFR[0] &= ~(GPIO_AFRL_AFSEL2_Msk | GPIO_AFRL_AFSEL3_Msk);
        GPIOA->AFR[0] |=  (7U << GPIO_AFRL_AFSEL2_Pos) | (7U << GPIO_AFRL_AFSEL3_Pos);

        // 16 MHz APB1 / (16 * 460800) = 2.170 -> Mantissa = 2, Fraction = 3 -> BRR = 35 (~0.79% err)
        USART2->BRR = 35U;
        USART2->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE | USART_CR1_UE;

        NVIC_SetPriority(USART2_IRQn, 1U);
        NVIC_EnableIRQ(USART2_IRQn);
    }

    // 0xFF -> 0b11111111 -> 15 * 16 + 15 -> 255
    static inline void on_irq() noexcept {
        const uint32_t sr = USART2->SR;
        if ((sr & (USART_SR_RXNE | USART_SR_ORE)) != 0U) {
            const uint8_t byte = static_cast<uint8_t>(USART2->DR & 0xFFU);
            if (!rx_ring_.try_push(byte)) {
                dropped_bytes_.fetch_add(1U, std::memory_order_relaxed);
            }
        }
    }

    static bool poll_frame(std::array<int8_t, kHopSamples>& out_frame) noexcept {
        uint8_t byte = 0U;
        while (rx_ring_.try_pop(byte)) {
            switch (state_) {
                case ParseState::WaitSync0:
                    if (byte == kSync0) {
                        state_ = ParseState::WaitSync1;
                    } else if (byte == 0xDDU) {
                        state_ = ParseState::WaitCmd;
                    }
                    break;

                case ParseState::WaitCmd:
                    if (byte == static_cast<uint8_t>('R')) {
                        record_mode_ = true;
                    } else if (byte == static_cast<uint8_t>('I')) {
                        record_mode_ = false;
                    }
                    state_ = ParseState::WaitSync0;
                    break;

                case ParseState::WaitSync1:
                    if (byte == kSync1) {
                        payload_idx_ = 0U;
                        xor_acc_ = 0U;
                        state_ = ParseState::Payload;
                    } else if (byte != kSync0) {
                        state_ = ParseState::WaitSync0;
                    }
                    break;

                case ParseState::Payload:
                    frame_buf_[payload_idx_++] = static_cast<int8_t>(byte);
                    xor_acc_ ^= byte;
                    if (payload_idx_ == kHopSamples) {
                        state_ = ParseState::Checksum;
                    }
                    break;

                case ParseState::Checksum:
                    state_ = ParseState::WaitSync0;
                    if (byte == xor_acc_) {
                        out_frame = frame_buf_;
                        ++valid_frames_;
                        return true;
                    }
                    ++bad_checksums_;
                    break;
            }
        }
        return false;
    }

    static void write_str(const char* s) noexcept {
        while (*s != '\0') {
            while ((USART2->SR & USART_SR_TXE) == 0U) {}
            USART2->DR = static_cast<uint8_t>(*s++);
        }
    }

    static void write_int(int32_t v) noexcept {
        if (v < 0) {
            while ((USART2->SR & USART_SR_TXE) == 0U) {}
            USART2->DR = static_cast<uint8_t>('-');
            v = -v;
        }
        char buf[12];
        int idx = 0;
        do {
            buf[idx++] = static_cast<char>('0' + (v % 10));
            v /= 10;
        } while (v > 0);
        while (idx > 0) {
            while ((USART2->SR & USART_SR_TXE) == 0U) {}
            USART2->DR = static_cast<uint8_t>(buf[--idx]);
        }
    }

    static uint32_t valid_frames() noexcept { return valid_frames_; }
    static uint32_t bad_checksums() noexcept { return bad_checksums_; }
    static uint32_t dropped_bytes() noexcept {
        return dropped_bytes_.load(std::memory_order_relaxed);
    }

    static void send_mel_frame(const std::array<int8_t, 16>& mel) noexcept {
        write_byte(0xBBU);
        write_byte(0x66U);
        uint8_t csum = 0U;
        for (int8_t v : mel) {
            const uint8_t b = static_cast<uint8_t>(v);
            write_byte(b);
            csum ^= b;
        }
        write_byte(csum);
    }

    static void send_stats_packet(uint32_t dsp_cycles, uint32_t valid_frames, uint32_t dropped) noexcept {
        write_byte(0xCCU);
        write_byte(0x77U);
        uint8_t csum = 0U;
        auto send_u32 = [&](uint32_t val) {
            for (int shift = 0; shift < 32; shift += 8) {
                const uint8_t b = static_cast<uint8_t>((val >> shift) & 0xFFU);
                write_byte(b);
                csum ^= b;
            }
        };
        send_u32(dsp_cycles);
        send_u32(valid_frames);
        send_u32(dropped);
        write_byte(csum);
    }

    static bool is_record_mode() noexcept { return record_mode_; }

private:
    enum class ParseState : uint8_t {
        WaitCmd,
        WaitSync0,
        WaitSync1,
        Payload,
        Checksum
    };

    static inline void write_byte(uint8_t b) noexcept {
        while ((USART2->SR & USART_SR_TXE) == 0U) {}
        USART2->DR = b;
    }

    static inline SpscRingBuffer<uint8_t, 2048> rx_ring_{};
    static inline std::atomic<uint32_t> dropped_bytes_{0U};
    static inline ParseState state_{ParseState::WaitSync0};
    static inline std::array<int8_t, kHopSamples> frame_buf_{};
    static inline std::size_t payload_idx_{0U};
    static inline uint8_t xor_acc_{0U};
    static inline uint32_t valid_frames_{0U};
    static inline uint32_t bad_checksums_{0U};
    static inline bool record_mode_{false};
};