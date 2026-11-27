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
target_include_directories(dataplane PUBLIC src)
target_compile_options(dataplane PRIVATE -Wall -Wextra -Wpedantic)

add_library(packet_io STATIC src/net/packet_io.cpp)
target_link_libraries(packet_io PUBLIC dataplane)
target_compile_options(packet_io PRIVATE -Wall -Wextra -Wpedantic)

lab_executable(gtp_tunnel src/gtp_tunnel.cpp)
lab_executable(rtcm_server src/rtcm_server.cpp)
lab_executable(rover_client src/rover_client.cpp)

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
endif()
