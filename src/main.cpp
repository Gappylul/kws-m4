#include "stm32f401xe.h"

int main() {
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
    (void)RCC->AHB1ENR;

    GPIOA->MODER &= ~GPIO_MODER_MODER5_Msk;
    GPIOA->MODER |=  (1U << GPIO_MODER_MODER5_Pos);

    while (true) {
        GPIOA->ODR ^= GPIO_ODR_OD5;
        for (int i = 0; i < 400000; ++i) {
            __NOP();
        }
    }
}