# STM32F401RE Bare-Metal C++20 CMSIS Template

Minimal bare-metal C++20 template for the **STM32F401RE (Nucleo-F401RE)** with CMSIS-Core, STM32F4 device headers, custom linker script, FPU-enabled startup assembly, CMake cross-compilation, and OpenOCD flashing/debugging.

## Create a New Project from This Template

```bash
gh repo create my-arm-project --template <your-github-username>/stm32f4-cmsis-template --public --clone
cd my-arm-project
make flash