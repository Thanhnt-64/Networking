cmake_minimum_required(VERSION 3.20)
project(gnss_5g_lab LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

function(lab_executable name)
    add_executable(${name} ${ARGN})
    target_include_directories(${name} PRIVATE include)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic)
endfunction()

add_library(dataplane STATIC src/net/dataplane.cpp)
target_include_directories(dataplane PUBLIC src PRIVATE include)
target_compile_options(dataplane PRIVATE -Wall -Wextra -Wpedantic)

add_library(packet_io STATIC src/net/packet_io.cpp)
target_link_libraries(packet_io PUBLIC dataplane)
target_compile_options(packet_io PRIVATE -Wall -Wextra -Wpedantic)

add_library(tunnel_session STATIC src/tunnel/session.cpp)
target_include_directories(tunnel_session PUBLIC include src)
target_compile_options(tunnel_session PRIVATE -Wall -Wextra -Wpedantic)

add_library(tunnel_reactor STATIC src/tunnel/reactor.cpp)
target_link_libraries(tunnel_reactor PUBLIC tunnel_session)
target_compile_options(tunnel_reactor PRIVATE -Wall -Wextra -Wpedantic)

lab_executable(gtp_tunnel src/gtp_tunnel.cpp)
target_link_libraries(gtp_tunnel PRIVATE tunnel_reactor)
find_package(Threads REQUIRED)
lab_executable(rtcm_server src/rtcm_server.cpp)
target_link_libraries(rtcm_server PRIVATE Threads::Threads)
lab_executable(rover_client src/rover_client.cpp)

find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)
lab_executable(sftp_server src/sftp/main.cpp src/sftp/sftp.cpp src/sftp/ssh_server.cpp
    src/sftp/ssh_transport.cpp src/sftp/ssh_crypto.cpp)
target_link_libraries(sftp_server PRIVATE OpenSSL::Crypto)

lab_executable(l2_switch src/switch.cpp)
target_link_libraries(l2_switch PRIVATE packet_io)
lab_executable(ipv4_router src/router.cpp)
target_link_libraries(ipv4_router PRIVATE packet_io)

include(CTest)
if(BUILD_TESTING)
    lab_executable(codec_tests tests/codec_tests.cpp)
    add_test(NAME codec COMMAND codec_tests)
    lab_executable(dataplane_test tests/dataplane_test.cpp)
    target_link_libraries(dataplane_test PRIVATE dataplane)
    add_test(NAME dataplane COMMAND dataplane_test)
    lab_executable(session_test tests/session_test.cpp)
    target_link_libraries(session_test PRIVATE tunnel_session)
    add_test(NAME session COMMAND session_test)
    lab_executable(prefix_table_test tests/prefix_table_test.cpp)
    target_link_libraries(prefix_table_test PRIVATE dataplane)
    add_test(NAME prefix_table COMMAND prefix_table_test)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME replay_loopback
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_loopback.py
            $<TARGET_FILE:rtcm_server> $<TARGET_FILE:rover_client>
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/fixture.py)
    lab_executable(reactor_test_driver tests/reactor_driver.cpp)
    target_link_libraries(reactor_test_driver PRIVATE tunnel_reactor)
    add_test(NAME reactor_loopback
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/reactor_loopback.py
            $<TARGET_FILE:reactor_test_driver>)
    add_test(NAME sftp_loopback
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/sftp_loopback.py
            $<TARGET_FILE:sftp_server>)
    set_tests_properties(replay_loopback reactor_loopback PROPERTIES TIMEOUT 15)
    set_tests_properties(sftp_loopback PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
endif()
