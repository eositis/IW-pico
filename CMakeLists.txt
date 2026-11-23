cmake_minimum_required(VERSION 3.16)

# iw-pico: Apple II ImageWriter emulation on a2pico, streaming PWG raster to
# an IPP printer. The same core builds two ways:
#   - host (default): native test binaries in tests/native
#   - firmware (-DIW_PICO_FIRMWARE=ON -DPICO_SDK_PATH=...): RP2350 UF2
option(IW_PICO_FIRMWARE "Build the RP2350 a2pico firmware instead of host tools" OFF)

if(IW_PICO_FIRMWARE)
  # ---- Firmware build (Milestone M3 wires board.c + core1 into this) ----
  include(pico_sdk_import.cmake)
  project(iw_pico_firmware C CXX ASM)
  set(CMAKE_C_STANDARD 11)
  set(CMAKE_CXX_STANDARD 17)
  pico_sdk_init()
  message(FATAL_ERROR "Firmware target is completed in Milestone M3; see "
                      "docs/iw-pico_implementation_plan.md")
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
    net/jobstream.cpp)
  target_include_directories(iwcore PUBLIC ${CMAKE_CURRENT_LIST_DIR})

  enable_testing()  # must precede add_subdirectory for CTest to see tests
  add_subdirectory(tests/native)
endif()
