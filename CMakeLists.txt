cmake_minimum_required(VERSION 3.13)

if (NOT DEFINED ENV{PICO_SDK_PATH})
    if (DEFINED PICO_SDK_PATH)
        set(ENV{PICO_SDK_PATH} "${PICO_SDK_PATH}")
    else()
        message(FATAL_ERROR "set PICO_SDK_PATH to the pico-sdk checkout")
    endif()
endif()

include($ENV{PICO_SDK_PATH}/pico_sdk_init.cmake)

project(pico2bsd C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

# Default Wi-Fi credentials for the rp2350sim boards in boards/. Override with
# -DPICO2BSD_WIFI_SSID=... -DPICO2BSD_WIFI_PASS=....
set(PICO2BSD_WIFI_SSID "Test Network" CACHE STRING "Default Wi-Fi SSID")
set(PICO2BSD_WIFI_PASS "secret123" CACHE STRING "Default Wi-Fi passphrase")
set(PICO2BSD_ROOT_PASSWORD "freebsd" CACHE STRING "SSH root password")

# Core-1 firmware: raw CYW43439 Ethernet bridge + Pico SDK runtime. Core 0 then
# jumps to the FreeBSD kernel linked at 0x10100000.
add_executable(pico2bsd_netraw
    src/main.c
    src/heap.c
    src/rawbridge.c)
target_include_directories(pico2bsd_netraw PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(pico2bsd_netraw PRIVATE
    PICO2BSD_WIFI_SSID="${PICO2BSD_WIFI_SSID}"
    PICO2BSD_WIFI_PASS="${PICO2BSD_WIFI_PASS}"
    CYW43_LWIP=0)
target_link_libraries(pico2bsd_netraw
    pico_stdlib
    pico_cyw43_arch_poll
    hardware_pio
    hardware_dma
    hardware_watchdog
    hardware_sync
    pico_multicore)
target_link_options(pico2bsd_netraw PRIVATE
    "-Wl,--defsym=HEAP_LIMIT=0x20008000"
    "-Wl,--wrap=sleep_ms"
    "-Wl,--wrap=cyw43_delay_ms"
    "-Wl,--wrap=cyw43_delay_us")
pico_enable_stdio_uart(pico2bsd_netraw 0)
pico_enable_stdio_usb(pico2bsd_netraw 0)
