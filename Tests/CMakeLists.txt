add_executable(
    AirPodsDomainTests

    AirPodsDomainTests.cpp
)

target_link_libraries(
    AirPodsDomainTests

    PRIVATE
    apd_core
    apd_presentation
    Qt5::Test
)

target_include_directories(AirPodsDomainTests PRIVATE "${CMAKE_SOURCE_DIR}")

target_compile_definitions(
    AirPodsDomainTests PRIVATE APD_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

add_test(NAME AirPodsDomainTests COMMAND AirPodsDomainTests)

add_executable(
    AapDomainTests

    AapDomainTests.cpp
)

target_link_libraries(
    AapDomainTests

    PRIVATE
    apd_domain
    Qt5::Test
)

target_include_directories(AapDomainTests PRIVATE "${CMAKE_SOURCE_DIR}")
add_test(NAME AapDomainTests COMMAND AapDomainTests)

add_executable(
    AacpStateMergeTests

    AacpStateMergeTests.cpp
)

target_link_libraries(
    AacpStateMergeTests

    PRIVATE
    apd_core
    Qt5::Test
)

target_include_directories(AacpStateMergeTests PRIVATE "${CMAKE_SOURCE_DIR}")
add_test(NAME AacpStateMergeTests COMMAND AacpStateMergeTests)

add_executable(
    AacpSessionTests

    AacpSessionTests.cpp
)

target_link_libraries(
    AacpSessionTests

    PRIVATE
    apd_core
    apd_aacp_bridge
    Qt5::Test
)

target_include_directories(AacpSessionTests PRIVATE "${CMAKE_SOURCE_DIR}")
target_compile_definitions(AacpSessionTests PRIVATE APD_AACP_BRIDGE_TEST_HOOKS APD_OS_WIN)
add_test(NAME AacpSessionTests COMMAND AacpSessionTests)

add_executable(
    AacpBridgeTests

    AacpBridgeTests.cpp
)

target_link_libraries(
    AacpBridgeTests

    PRIVATE
    apd_aacp_bridge
    Qt5::Test
)

target_include_directories(AacpBridgeTests PRIVATE "${CMAKE_SOURCE_DIR}")
target_compile_definitions(AacpBridgeTests PRIVATE APD_AACP_BRIDGE_TEST_HOOKS APD_OS_WIN)
add_test(NAME AacpBridgeTests COMMAND AacpBridgeTests)

add_executable(
    AacpBridgeIoTests

    AacpBridgeIoTests.cpp
)

target_link_libraries(
    AacpBridgeIoTests

    PRIVATE
    apd_aacp_bridge
    Qt5::Test
)

target_include_directories(AacpBridgeIoTests PRIVATE "${CMAKE_SOURCE_DIR}")
target_compile_definitions(AacpBridgeIoTests PRIVATE APD_AACP_BRIDGE_TEST_HOOKS APD_OS_WIN)
add_test(NAME AacpBridgeIoTests COMMAND AacpBridgeIoTests)
