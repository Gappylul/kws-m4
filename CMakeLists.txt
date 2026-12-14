cmake_minimum_required(VERSION 3.20)
project(firmware C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CPU_FLAGS
    -mcpu=cortex-m4
    -mthumb
    -mfpu=fpv4-sp-d16
    -mfloat-abi=hard
)

add_compile_options(
    ${CPU_FLAGS}
    -ffunction-sections
    -fdata-sections
    -Wall
    -Wextra
    -Wpedantic
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-threadsafe-statics>
)

set(CMSIS_DSP_DIR ${CMAKE_SOURCE_DIR}/third_party/CMSIS-DSP)
set(CMSIS_DSP_SOURCES
    ${CMSIS_DSP_DIR}/Source/TransformFunctions/arm_rfft_fast_init_f32.c
    ${CMSIS_DSP_DIR}/Source/TransformFunctions/arm_rfft_fast_f32.c
    ${CMSIS_DSP_DIR}/Source/TransformFunctions/arm_cfft_f32.c
    ${CMSIS_DSP_DIR}/Source/TransformFunctions/arm_cfft_init_f32.c
    ${CMSIS_DSP_DIR}/Source/TransformFunctions/arm_cfft_radix8_f32.c
    ${CMSIS_DSP_DIR}/Source/TransformFunctions/arm_bitreversal2.c
    ${CMSIS_DSP_DIR}/Source/CommonTables/arm_common_tables.c
    ${CMSIS_DSP_DIR}/Source/CommonTables/arm_const_structs.c
    ${CMSIS_DSP_DIR}/Source/ComplexMathFunctions/arm_cmplx_mag_f32.c
    ${CMSIS_DSP_DIR}/Source/BasicMathFunctions/arm_mult_f32.c
)

set(CMSIS_NN_DIR ${CMAKE_SOURCE_DIR}/third_party/CMSIS-NN)
file(GLOB CMSIS_NN_FC_SOURCES ${CMSIS_NN_DIR}/Source/FullyConnectedFunctions/*.c)
file(GLOB CMSIS_NN_SUPPORT_SOURCES ${CMSIS_NN_DIR}/Source/NNSupportFunctions/*.c)
set(CMSIS_NN_SOURCES ${CMSIS_NN_FC_SOURCES} ${CMSIS_NN_SUPPORT_SOURCES})

set_source_files_properties(${CMSIS_DSP_SOURCES} ${CMSIS_NN_SOURCES} PROPERTIES COMPILE_FLAGS "-w")

add_executable(${PROJECT_NAME}.elf
    startup.s
    src/main.cpp
    src/syscalls.cpp
    third_party/cmsis_device_f4/Source/Templates/system_stm32f4xx.c
    ${CMSIS_DSP_SOURCES}
    ${CMSIS_NN_SOURCES}
)

target_compile_definitions(${PROJECT_NAME}.elf PRIVATE
    STM32F401xE
    ARM_MATH_CM4
    ARM_MATH_DSP
    ARM_MATH_LOOPUNROLL
)

target_include_directories(${PROJECT_NAME}.elf PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party/CMSIS_6/CMSIS/Core/Include
    ${CMAKE_SOURCE_DIR}/third_party/cmsis_device_f4/Include
    ${CMSIS_DSP_DIR}/Include
    ${CMSIS_DSP_DIR}/PrivateInclude
    ${CMSIS_NN_DIR}/Include
)

target_link_options(${PROJECT_NAME}.elf PRIVATE
    ${CPU_FLAGS}
    -T${CMAKE_SOURCE_DIR}/linker.ld
    -Wl,--gc-sections
    -Wl,--no-warn-rwx-segments
    -Wl,-Map=${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map
    --specs=nano.specs
    --specs=nosys.specs
)

add_custom_command(TARGET ${PROJECT_NAME}.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${PROJECT_NAME}.elf> ${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin
    COMMAND ${CMAKE_OBJCOPY} -O ihex   $<TARGET_FILE:${PROJECT_NAME}.elf> ${CMAKE_BINARY_DIR}/${PROJECT_NAME}.hex
    COMMAND ${CMAKE_SIZE} --format=berkeley $<TARGET_FILE:${PROJECT_NAME}.elf>
)

string(CONCAT CLANGD_ADD_FLAGS
    "    - --target=arm-none-eabi\n"
    "    - -mcpu=cortex-m4\n"
    "    - -mthumb\n"
    "    - -mfpu=fpv4-sp-d16\n"
    "    - -mfloat-abi=hard\n"
)
foreach(inc_dir IN LISTS CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)
    cmake_path(NORMAL_PATH inc_dir)
    if(NOT inc_dir MATCHES "/lib/gcc/")
        string(APPEND CLANGD_ADD_FLAGS "    - -isystem${inc_dir}\n")
    endif()
endforeach()

file(WRITE "${CMAKE_SOURCE_DIR}/.clangd"
"CompileFlags:\n  CompilationDatabase: build\n  Add:\n${CLANGD_ADD_FLAGS}"
)