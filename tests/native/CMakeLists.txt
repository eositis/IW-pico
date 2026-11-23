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
