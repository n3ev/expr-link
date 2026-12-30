# Firmware for two Raspberry Pi Pico 2 W boards. See "Pico 2 W" in the README.
#
#   export PICO_SDK_PATH=...   pico-sdk 2.x
#   make pico                  from the top folder
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico2_w CACHE STRING "")
include($ENV{PICO_SDK_PATH}/pico_sdk_init.cmake)
project(expr_link_pico C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(CORE ../../core)
foreach(role commander evaluator)
    if(role STREQUAL commander)
        set(name "expr-link board A")
    else()
        set(name "expr-link board B")
    endif()
    add_executable(${role}
        ../${role}_main.c ../console.c ../link_port.c ../screen.c
        board.c bus.c clock.c oled.c uart.c
        ${CORE}/expr.c ${CORE}/numfmt.c ${CORE}/crc16.c ${CORE}/cobs.c ${CORE}/proto.c ${CORE}/link.c)
    if(role STREQUAL evaluator)
        target_sources(${role} PRIVATE sensor.c)
    endif()
    target_include_directories(${role} PRIVATE . .. ${CORE})
    # The M33 has fused multiply-add, which would give different last digits from the tested host build
    target_compile_options(${role} PRIVATE -Wall -Wextra -ffp-contract=off)
    target_compile_definitions(${role} PRIVATE
        USBD_PRODUCT="${name}"              # so the PC can tell the two boards apart
        PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0
        PICO_STDIO_USB_STDOUT_TIMEOUT_US=100000
        PICO_STDIO_DEFAULT_CRLF=0
        PICO_STACK_SIZE=0x1000)
    target_link_libraries(${role} pico_stdlib pico_stdio_usb hardware_i2c hardware_watchdog)
    pico_enable_stdio_usb(${role} 1)
    pico_enable_stdio_uart(${role} 0)
    pico_set_float_implementation(${role} compiler)
    pico_add_extra_outputs(${role})
endforeach()
