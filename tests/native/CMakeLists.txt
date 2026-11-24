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
