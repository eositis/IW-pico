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
    net/mdns_browse.c
    cfg/cfg.c)
  target_include_directories(iw-pico PRIVATE ${CMAKE_CURRENT_LIST_DIR})

  # ---- build stamp -------------------------------------------------------
  # Every artifact a successful firmware link produces gets its own
  # number.  gen/iw_build.h always carries the *pending* number of the
  # next artifact; scripts/bump_build.cmake -- run POST_BUILD, i.e. only
  # after the elf/bin/hex/uf2 rules actually re-ran -- commits that number
  # into the tracked BUILD_NUM and prepares the next one, so BUILD_NUM
  # always names the last artifact that really built and the boot banner,
  # `status` and the ESC ~ S status page echo exactly what the flashed
  # uf2 is.
  #
  # Why the .relink marker: ninja computes its dirty set up front and
  # never re-evaluates mid-run, so any "write header, compile after"
  # scheme links one stamp behind.  .relink is touched only at the very
  # end of a successful build -- after every compile of the build that
  # preceded it -- so at the next build's load time it is newer than
  # main.cpp.o (the one TU that includes the header) and forces that TU
  # to recompile and the link to re-run, embedding the pending stamp the
  # previous build prepared before this build even started: no ordering
  # race exists.  Number committed == number linked, always; a build
  # interrupted before POST_BUILD commits nothing and burns no number.
  # Price: one TU recompile + relink per build, which is exactly what
  # "every uf2 knows its own identity" costs.  Commit BUILD_NUM together
  # with the work it was built from.
  set(IW_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
  file(MAKE_DIRECTORY ${IW_GEN_DIR})
  set(IW_STAMP_SCRIPT ${CMAKE_CURRENT_LIST_DIR}/scripts/bump_build.cmake)
  set(IW_STAMP_ARGS
    -DNUM_FILE=${CMAKE_CURRENT_LIST_DIR}/BUILD_NUM
    -DHEADER=${IW_GEN_DIR}/iw_build.h
    -DREPO_DIR=${CMAKE_CURRENT_LIST_DIR}
    -DTOUCH=${IW_GEN_DIR}/.relink)
  if(NOT EXISTS ${IW_GEN_DIR}/iw_build.h)
    execute_process(COMMAND ${CMAKE_COMMAND} ${IW_STAMP_ARGS} -DSEED=1
                    -P ${IW_STAMP_SCRIPT})
  endif()
  if(NOT EXISTS ${IW_GEN_DIR}/.relink)
    file(TOUCH ${IW_GEN_DIR}/.relink)
  endif()
  set_source_files_properties(pico/main.cpp PROPERTIES
    OBJECT_DEPENDS ${IW_GEN_DIR}/.relink)
  target_include_directories(iw-pico PRIVATE ${IW_GEN_DIR})
  add_custom_command(TARGET iw-pico POST_BUILD
    COMMAND ${CMAKE_COMMAND} ${IW_STAMP_ARGS} -P ${IW_STAMP_SCRIPT}
    COMMENT "Committing iw-pico build stamp")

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
    pico_mbedtls
    # One-shot _ipp / _ipps browse. The card answers iw-pico.local; it
    # does not advertise a printer service.
    pico_lwip_mdns)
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
    net/mdns_browse.c
    cfg/cfg.c)
  target_include_directories(iwcore PUBLIC ${CMAKE_CURRENT_LIST_DIR})

  enable_testing()  # must precede add_subdirectory for CTest to see tests
  add_subdirectory(tests/native)
endif()
