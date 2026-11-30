cmake_minimum_required(VERSION 3.16)

# iw-pico: Apple II ImageWriter emulation on a2pico, streaming PWG raster to
# an IPP printer. The same core builds two ways:
#   - host (default): native test binaries in tests/native
#   - firmware (-DIW_PICO_FIRMWARE=ON -DPICO_SDK_PATH=...): RP2350 UF2
option(IW_PICO_FIRMWARE "Build the RP2350 a2pico firmware instead of host tools" OFF)

if(IW_PICO_FIRMWARE)
  # ---- Firmware build: RP2350 (a2pico Lite W) ----------------------------
  # add_subdirectory first: it exports PICO_BOARD_HEADER_DIRS to this scope
  # and defers a2pico_init(), which creates the `a2pico` interface target
  # (PIO sources + generated headers) once the project exists.
  add_subdirectory(pico/a2pico a2pico_build)

  # RP2350A + radio, 4 MB QSPI: exactly the a2pico Lite W.  The SDK's stock
  # pico2_w header matches; a2pico's vendored a2pico2.h is kept for parity.
  # Must precede pico_sdk_import.cmake, which caches the pico/rp2040 default.
  set(PICO_BOARD pico2_w CACHE STRING "Board type")
  set(PICO_PLATFORM rp2350 CACHE STRING "Chip type")

  include(pico_sdk_import.cmake)
  project(iw_pico_firmware C CXX ASM)
  set(CMAKE_C_STANDARD 11)
  set(CMAKE_CXX_STANDARD 17)

  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING "Build type")
  endif()
  add_compile_options(-Wall -Wextra)

  pico_sdk_init()

  add_executable(iw-pico
    pico/main.cpp
    pico/console.c
    pico/flash_store.c
    apple/board.c
    apple/incbin.S
    iwcore/imagewriter.cpp
    iwcore/glyphs.cpp
    iwcore/bandpaper.cpp
    raster/pwg.cpp
    net/transport.cpp
    net/http_ipp.cpp
    net/jobstream.cpp
    net/lwip_transport.cpp
    cfg/cfg.c)
  target_include_directories(iw-pico PRIVATE ${CMAKE_CURRENT_LIST_DIR})

  # Vendored upstream files compile warning-clean upstream but not under our
  # -Wall -Wextra; keep them byte-identical and quiet instead of patching.
  set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/apple/board.c
    ${CMAKE_CURRENT_LIST_DIR}/pico/a2pico/a2pico2.c
    PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter;-Wno-ignored-qualifiers")

  # .incbin resolves the SSC ROM relative to the assembler CWD; give it the
  # apple dir and rebuild when the ROM image changes.
  set_source_files_properties(apple/incbin.S PROPERTIES
    COMPILE_OPTIONS "-I${CMAKE_CURRENT_LIST_DIR}/apple"
    OBJECT_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/apple/341-0065-A.bin)

  target_link_libraries(iw-pico PRIVATE
    a2pico
    hardware_gpio
    hardware_watchdog
    pico_multicore
    pico_stdlib
    # lwIP NO_SYS=1 serviced by a core-0 async helper (Alarm IRQ).  Pulls
    # pico_lwip_nosys + cyw43 driver; root dir on the include path supplies
    # lwipopts.h (SDK feature libs are INTERFACE sources, compiled into
    # this target, so they see it).  The Lite W runs the radio on PIO1,
    # which a2pico2.c leaves free when a2_radio is detected.
    pico_cyw43_arch_lwip_threadsafe_background
    # TLS client for IPPS (printers that answer plain IPP with 426).  The
    # mbedTLS feature set lives in mbedtls_config.h at the project root.
    pico_lwip_mbedtls
    pico_mbedtls)
  # The generated PIO header lands in the root build dir and the `a2pico`
  # interface target carries its include dir + ordering (pico_generate_pio_
  # header runs inside the deferred a2pico_init, same as upstream demos).

  # stdio-uart is OFF on purpose: the Apple II slot owns nearly every GPIO,
  # console I/O goes over USB CDC.
  pico_enable_stdio_uart(iw-pico 0)
  pico_enable_stdio_usb(iw-pico 1)
  pico_add_extra_outputs(iw-pico)
else()
  # ---- Host build: core + parity harness ----
  project(iw_pico_host C CXX)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  if(NOT CMAKE_BUILD_TYPE)
    # RelWithDebInfo: the parity suite allocates ~24 MB bitmaps per golden
    # page; -O0 byte-wise vector destruction makes the suite 10x slower.
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  add_compile_options(-Wall -Wextra)

  find_package(ZLIB REQUIRED)  # Page::compress for the golden reference

  add_library(iwcore STATIC
    iwcore/imagewriter.cpp
    iwcore/glyphs.cpp
    iwcore/bandpaper.cpp
    raster/pwg.cpp
    net/transport.cpp
    net/http_ipp.cpp
    net/jobstream.cpp
    cfg/cfg.c)
  target_include_directories(iwcore PUBLIC ${CMAKE_CURRENT_LIST_DIR})

  enable_testing()  # must precede add_subdirectory for CTest to see tests
  add_subdirectory(tests/native)
endif()
