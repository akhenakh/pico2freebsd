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
# Use the stock mbedTLS config (Pico's wrapper expects mbedtls_config.h at its root).
set(PICO_MBEDTLS_CONFIG_FILE "pico2bsd_mbedtls_config.h")
pico_sdk_init()

# Default Wi-Fi credentials for the rp2350sim board in boards/pico2bsd.yaml.
# Override with -DPICO2BSD_WIFI_SSID=... -DPICO2BSD_WIFI_PASS=... or leave
# empty to start without auto-joining and use 'wifi join' in the shell.
set(PICO2BSD_WIFI_SSID "Test Network" CACHE STRING "Default Wi-Fi SSID")
set(PICO2BSD_WIFI_PASS "secret123" CACHE STRING "Default Wi-Fi passphrase")
set(PICO2BSD_ROOT_PASSWORD "freebsd" CACHE STRING "SSH root password")

# FreeBSD 15.2-RELEASE sys/libkern sources, renamed with an fbsd_ prefix so
# they do not collide with newlib. SPDX BSD-2/3-Clause; see vendor/freebsd.
set(FREEBSD_LIBKERN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/freebsd/sys/libkern)
set(FREEBSD_LIBKERN_SRCS
    ${FREEBSD_LIBKERN_DIR}/ffs.c
    ${FREEBSD_LIBKERN_DIR}/memchr.c
    ${FREEBSD_LIBKERN_DIR}/memcmp.c
    ${FREEBSD_LIBKERN_DIR}/memset.c
    ${FREEBSD_LIBKERN_DIR}/strchr.c
    ${FREEBSD_LIBKERN_DIR}/strcmp.c
    ${FREEBSD_LIBKERN_DIR}/strcpy.c
    ${FREEBSD_LIBKERN_DIR}/strcspn.c
    ${FREEBSD_LIBKERN_DIR}/strlcat.c
    ${FREEBSD_LIBKERN_DIR}/strlcpy.c
    ${FREEBSD_LIBKERN_DIR}/strlen.c
    ${FREEBSD_LIBKERN_DIR}/strncmp.c
    ${FREEBSD_LIBKERN_DIR}/strncpy.c
    ${FREEBSD_LIBKERN_DIR}/strnlen.c
    ${FREEBSD_LIBKERN_DIR}/strrchr.c
    ${FREEBSD_LIBKERN_DIR}/strsep.c
    ${FREEBSD_LIBKERN_DIR}/strspn.c
    ${FREEBSD_LIBKERN_DIR}/strstr.c
)
add_library(freebsd_kern STATIC ${FREEBSD_LIBKERN_SRCS})
target_include_directories(freebsd_kern PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/compat)
target_compile_definitions(freebsd_kern PRIVATE
    ffs=fbsd_ffs
    memchr=fbsd_memchr
    memcmp=fbsd_memcmp
    memset=fbsd_memset
    strchr=fbsd_strchr
    strcmp=fbsd_strcmp
    strcpy=fbsd_strcpy
    strcspn=fbsd_strcspn
    strlcat=fbsd_strlcat
    strlcpy=fbsd_strlcpy
    strlen=fbsd_strlen
    strncmp=fbsd_strncmp
    strncpy=fbsd_strncpy
    strnlen=fbsd_strnlen
    strrchr=fbsd_strrchr
    strsep=fbsd_strsep
    strspn=fbsd_strspn
    strstr=fbsd_strstr)

add_executable(pico2bsd
    src/main.c
    src/kernel.c
    src/mailbox.c
    src/netlog.c
    src/net.c
    src/netcmd.c
    src/fs.c
    src/shell.c
    src/wifi.c
    src/ssh.c
    sys/arm/rp2350/platform.c)
target_include_directories(pico2bsd PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/sys/arm/rp2350)
target_compile_definitions(pico2bsd PRIVATE
    PICO2BSD_WIFI_SSID="${PICO2BSD_WIFI_SSID}"
    PICO2BSD_WIFI_PASS="${PICO2BSD_WIFI_PASS}"
    PICO2BSD_ROOT_PASSWORD="${PICO2BSD_ROOT_PASSWORD}"
    MBEDTLS_NO_PLATFORM_ENTROPY
    MBEDTLS_ENTROPY_HARDWARE_ALT
    MBEDTLS_PLATFORM_MS_TIME_ALT)
target_link_libraries(pico2bsd
    pico_stdlib
    pico_cyw43_arch_lwip_poll
    hardware_pio
    hardware_dma
    hardware_watchdog
    hardware_sync
    pico_multicore
    pico_mbedtls_crypto
    pico_mbedtls_headers
    freebsd_kern)

# USB CDC console, matching the rest of the RP2350 OS ports.
pico_enable_stdio_uart(pico2bsd 0)
pico_enable_stdio_usb(pico2bsd 1)
pico_add_extra_outputs(pico2bsd)

# M5 combined image: Pico SDK runtime + core-1 network stack; core 0 then
# jumps to the FreeBSD kernel linked at 0x10100000.
add_executable(pico2bsd_net
    src/main_m5.c
    src/m5_heap.c
    src/kernel.c
    src/mailbox.c
    src/netlog.c
    src/net.c
    src/netcmd.c
    src/wifi.c
    src/ssh.c
    sys/arm/rp2350/platform.c)
target_include_directories(pico2bsd_net PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/sys/arm/rp2350)
target_compile_definitions(pico2bsd_net PRIVATE
    PICO2BSD_WIFI_SSID="${PICO2BSD_WIFI_SSID}"
    PICO2BSD_WIFI_PASS="${PICO2BSD_WIFI_PASS}"
    PICO2BSD_ROOT_PASSWORD="${PICO2BSD_ROOT_PASSWORD}"
    MBEDTLS_NO_PLATFORM_ENTROPY
    MBEDTLS_ENTROPY_HARDWARE_ALT
    MBEDTLS_PLATFORM_MS_TIME_ALT)
target_link_libraries(pico2bsd_net
    pico_stdlib
    pico_cyw43_arch_lwip_poll
    hardware_pio
    hardware_dma
    hardware_watchdog
    hardware_sync
    pico_multicore
    pico_mbedtls_crypto
    pico_mbedtls_headers
    freebsd_kern)
target_link_options(pico2bsd_net PRIVATE
    "-Wl,--defsym=HEAP_LIMIT=0x20046000"
    "-Wl,--wrap=sleep_ms")
pico_enable_stdio_uart(pico2bsd_net 0)
pico_enable_stdio_usb(pico2bsd_net 0)


# M6b combined image: raw CYW43439 Ethernet bridge on core 1 (no lwIP) and
# FreeBSD core 0 linked at 0x10100000.  Core 1 SRAM/heap stays below 0x20008000.
add_executable(pico2bsd_netraw
    src/main_m6.c
    src/m5_heap.c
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
    "-Wl,--wrap=sleep_ms")
pico_enable_stdio_uart(pico2bsd_netraw 0)
pico_enable_stdio_usb(pico2bsd_netraw 0)
