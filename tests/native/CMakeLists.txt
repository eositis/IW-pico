# Native parity harness: golden desktop rasteriser (Page, zlib-backed, as
# driven by job.cpp semantics) vs BandPaper + PWG encoder.
add_executable(parity_test
  parity_test.cpp
  ${CMAKE_SOURCE_DIR}/iwcore/page.cpp)
target_link_libraries(parity_test PRIVATE iwcore ZLIB::ZLIB)

add_test(NAME parity COMMAND parity_test)
