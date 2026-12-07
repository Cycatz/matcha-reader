add_executable(UsbTransferProtocolTest
  UsbTransferProtocolTest.cpp
  ${REPO_ROOT}/src/network/UsbTransferProtocol.cpp
)
target_include_directories(UsbTransferProtocolTest PRIVATE ${REPO_ROOT}/src/network ${REPO_ROOT}/lib/FsHelpers)
target_link_libraries(UsbTransferProtocolTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(UsbTransferProtocolTest)
