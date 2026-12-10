cmake_minimum_required(VERSION 3.16)

# iw-pico: Apple II ImageWriter emulation on a2pico, streaming PWG raster to
# an IPP printer. The same core builds two ways:
#   - host (default): native test binaries in tests/native
#   - firmware (-DIW_PICO_FIRMWARE=ON -DPICO_SDK_PATH=...): RP2350 UF2
option(IW_PICO_FIRMWARE "Build the RP2350 a2pico firmware instead of host tools" OFF)

if(IW_PICO_FIRMWARE)
  # ---- Firmware build: RP2350 (a2pico Lite W) ----------------------------
  # FetchContent first: a2pico's CMakeLists exports PICO_BOARD_HEADER_DIRS
  # to this scope and defers a2pico_init(), which creates the `a2pico`
  # interface target (PIO sources + generated headers) once the project
  # exists. GIT_TAG main tracks Oliver's library; a pin would freeze the
  # board headers and the shared Wi-Fi sector the way a vendored copy did.
  # The host branch below does not fetch it.
  include(FetchContent)
  FetchContent_Declare(a2pico
    GIT_REPOSITORY https://github.com/oliverschmidt/a2pico.git
    GIT_TAG main)
  FetchContent_MakeAvailable(a2pico)

  # Board header comes from the fetched a2pico tree (boards/a2pico2.h).
  # Must precede pico_sdk_import.cmake, which caches the pico/rp2040 default.
  # FORCE: an existing build directory may still have pico2_w cached.
  set(PICO_BOARD a2pico2 CACHE STRING "Board type" FORCE)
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
    pico/panel.cpp
    pico/flash_store.c
    apple/board.c
    apple/incbin.S
    ${CMAKE_CURRENT_BINARY_DIR}/panel/blob.S
    iwcore/imagewriter.cpp
    iwcore/glyphs.cpp
    iwcore/bandpaper.cpp
    raster/pwg.cpp
    net/transport.cpp
    net/http_ipp.cpp
    net/jobstream.cpp
    net/lwip_transport.cpp
    net/mdns_browse.c
    apple2/panel/page.c
    apple2/trigger.c
    cfg/cfg.c
    report/report.c)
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
  set(IW_TOKEN_FILE ${CMAKE_CURRENT_LIST_DIR}/tools/diag-inbox/token)
  add_custom_command(
    OUTPUT ${IW_GEN_DIR}/iw_report_token.h
    COMMAND ${CMAKE_COMMAND}
            -DTOKEN_FILE=${IW_TOKEN_FILE}
            -DOUT=${IW_GEN_DIR}/iw_report_token.h
            -P ${CMAKE_CURRENT_LIST_DIR}/scripts/embed_token.cmake
    DEPENDS ${IW_TOKEN_FILE}
            ${CMAKE_CURRENT_LIST_DIR}/scripts/embed_token.cmake
    VERBATIM)
  set_source_files_properties(pico/main.cpp PROPERTIES
    OBJECT_DEPENDS "${IW_GEN_DIR}/.relink;${IW_GEN_DIR}/iw_report_token.h")
  target_include_directories(iw-pico PRIVATE ${IW_GEN_DIR})
  add_custom_command(TARGET iw-pico POST_BUILD
    COMMAND ${CMAKE_COMMAND} ${IW_STAMP_ARGS} -P ${IW_STAMP_SCRIPT}
    COMMENT "Committing iw-pico build stamp")

  # Upstream files compile warning-clean upstream but not under our
  # -Wall -Wextra; keep them unmodified and quiet instead of patching.
  set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/apple/board.c
    ${a2pico_SOURCE_DIR}/a2pico2.c
    PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter;-Wno-ignored-qualifiers")

  # .incbin resolves the SSC ROM relative to the assembler CWD; give it the
  # apple dir and rebuild when the ROM image changes.
  set_source_files_properties(apple/incbin.S PROPERTIES
    COMPILE_OPTIONS "-I${CMAKE_CURRENT_LIST_DIR}/apple"
    OBJECT_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/apple/341-0065-A.bin)

  # Panel bootstrap ($C800) and the program it loads at $9000. ca65, not a
  # disk file: both images are linked into the UF2.
  set(PANEL_DIR ${CMAKE_CURRENT_BINARY_DIR}/panel)
  file(MAKE_DIRECTORY ${PANEL_DIR})
  find_program(IW_CA65 ca65 REQUIRED)
  find_program(IW_LD65 ld65 REQUIRED)
  add_custom_command(
    OUTPUT ${PANEL_DIR}/panel_rom.bin ${PANEL_DIR}/panel_app.bin
    COMMAND ${IW_CA65} --cpu 6502 -o ${PANEL_DIR}/rom.o
            ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/rom.s
    COMMAND ${IW_LD65} -C ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/rom.cfg
            -o ${PANEL_DIR}/panel_rom.bin ${PANEL_DIR}/rom.o
    COMMAND ${IW_CA65} --cpu 6502 -o ${PANEL_DIR}/app.o
            ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/panel.s
    COMMAND ${IW_LD65} -C ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/app.cfg
            -o ${PANEL_DIR}/panel_app.bin ${PANEL_DIR}/app.o
    DEPENDS
      ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/rom.s
      ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/panel.s
      ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/rom.cfg
      ${CMAKE_CURRENT_LIST_DIR}/apple2/panel/app.cfg
    VERBATIM)
  file(WRITE ${PANEL_DIR}/blob.S
".section .time_critical.panel_rom
.global panel_rom
.type panel_rom, %object
.balign 4
panel_rom:
.incbin \"${PANEL_DIR}/panel_rom.bin\"
.global panel_rom_end
panel_rom_end:

.section .rodata
.global panel_app
.type panel_app, %object
.balign 4
panel_app:
.incbin \"${PANEL_DIR}/panel_app.bin\"
.global panel_app_end
panel_app_end:
")
  set_source_files_properties(${PANEL_DIR}/blob.S PROPERTIES
    OBJECT_DEPENDS "${PANEL_DIR}/panel_rom.bin;${PANEL_DIR}/panel_app.bin")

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
    apple2/panel/page.c
    apple2/trigger.c
    cfg/cfg.c
    report/report.c)
  target_include_directories(iwcore PUBLIC ${CMAKE_CURRENT_LIST_DIR})
  # Test double for a2pico_flashsize() on the 2 MB a2pico2 map (Wi-Fi
  # record at 0x1FE000). The firmware calls the real function instead.
  target_compile_definitions(iwcore PUBLIC IW_CFG_WIFI_OFF=0x1FE000u)

  enable_testing()  # must precede add_subdirectory for CTest to see tests
  add_subdirectory(tests/native)
endif()
