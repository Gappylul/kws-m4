#pragma once

#include "stm32f401xe.h"
#include <cstdint>

class DwtProfiler {
public:
    static void init() noexcept {
        DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0U;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    }

    static inline uint32_t now() noexcept {
        return DWT->CYCCNT;
    }
};