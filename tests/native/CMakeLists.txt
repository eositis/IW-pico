# Native parity harness: golden desktop rasteriser (Page, zlib-backed, as
# driven by job.cpp semantics) vs BandPaper + PWG encoder.
add_executable(parity_test
  parity_test.cpp
  ${CMAKE_SOURCE_DIR}/iwcore/page.cpp)
target_link_libraries(parity_test PRIVATE iwcore ZLIB::ZLIB)

add_test(NAME parity COMMAND parity_test)

# End-to-end: BandPaper -> JobStream -> POSIX socket. Needs mock_ipp.py,
# so it runs through the driver script which starts/stops the oracle.
add_executable(e2e_test
  e2e_test.cpp
  posix_transport.c)
target_link_libraries(e2e_test PRIVATE iwcore)
target_include_directories(e2e_test PRIVATE ${CMAKE_CURRENT_LIST_DIR})

add_test(NAME e2e_host
  COMMAND ${CMAKE_SOURCE_DIR}/scripts/e2e_host.sh ${CMAKE_BINARY_DIR})

# Settings store: cfg/ against a RAM NOR-flash mock.
add_executable(cfg_test cfg_test.cpp)
target_link_libraries(cfg_test PRIVATE iwcore)
add_test(NAME cfg COMMAND cfg_test)

# srgb24 compositing + mono flatten (no network).
add_executable(color_test color_test.cpp)
target_link_libraries(color_test PRIVATE iwcore)
add_test(NAME color COMMAND color_test)

# Settings console: command parsing/validation/persistence via the same mock.
add_executable(console_test
  console_test.cpp
  ${CMAKE_SOURCE_DIR}/pico/console.c)
target_link_libraries(console_test PRIVATE iwcore)
add_test(NAME console COMMAND console_test)

# IPP request builder: strict RFC 8010 wire form (regression guard for the
# double-tagged attribute stream real printers reject with 0x0408).
add_executable(ipp_test ipp_test.cpp)
target_link_libraries(ipp_test PRIVATE iwcore)
add_test(NAME ipp COMMAND ipp_test)

# mDNS browse: one uncompressed answer updates a printer slot. No multicast.
add_executable(mdns_browse_test mdns_browse_test.cpp)
target_link_libraries(mdns_browse_test PRIVATE iwcore)
add_test(NAME mdns_browse COMMAND mdns_browse_test)

# TLS plumbing around JobStream (scheme handling, tls flag, ipps printer-uri,
# stale keep-alive replacement) over an in-memory fake transport.
add_executable(jobstream_tls_test jobstream_tls_test.cpp)
target_link_libraries(jobstream_tls_test PRIVATE iwcore)
add_test(NAME jobstream_tls COMMAND jobstream_tls_test)

# A lagging network must never drop ink (ring occupancy incl. rollback).
add_executable(band_backpressure_test band_backpressure_test.cpp)
target_link_libraries(band_backpressure_test PRIVATE iwcore)
add_test(NAME band_backpressure COMMAND band_backpressure_test)

# Text sheets (sample, diagnostics) through the small color ring.
add_executable(sheet_ring_test sheet_ring_test.cpp)
target_link_libraries(sheet_ring_test PRIVATE iwcore)
add_test(NAME sheet_ring COMMAND sheet_ring_test)

# Idle-flush page close sends the head to the top of the next sheet.
add_executable(newpage_test newpage_test.cpp)
target_link_libraries(newpage_test PRIVATE iwcore)
add_test(NAME newpage COMMAND newpage_test)

add_executable(panel_page_test panel_page_test.cpp)
target_link_libraries(panel_page_test PRIVATE iwcore)
add_test(NAME panel_page COMMAND panel_page_test)

add_executable(report_test report_test.cpp)
target_link_libraries(report_test PRIVATE iwcore)
add_test(NAME report COMMAND report_test)

add_executable(diag_sheet_test diag_sheet_test.cpp)
target_link_libraries(diag_sheet_test PRIVATE iwcore)
add_test(NAME diag_sheet COMMAND diag_sheet_test)

add_executable(apple_trig_test apple_trig_test.cpp)
target_link_libraries(apple_trig_test PRIVATE iwcore)
add_test(NAME apple_trig COMMAND apple_trig_test)

# Graphics band spacing, atGround(), TraceLog.
add_executable(graphics_trace_test graphics_trace_test.cpp)
target_link_libraries(graphics_trace_test PRIVATE iwcore)
add_test(NAME graphics_trace COMMAND graphics_trace_test)
