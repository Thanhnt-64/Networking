cmake_minimum_required(VERSION 3.20)
project(rpl_lab LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rpl_core src/wire.cpp src/node.cpp src/simulator.cpp)
target_include_directories(rpl_core PUBLIC include)

add_executable(rpl_sim src/main.cpp)
target_link_libraries(rpl_sim PRIVATE rpl_core)

foreach(target rpl_core rpl_sim)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

include(CTest)
if(BUILD_TESTING)
    add_executable(rpl_tests tests/rpl_tests.cpp)
    target_link_libraries(rpl_tests PRIVATE rpl_core)
    target_compile_options(rpl_tests PRIVATE -Wall -Wextra -Wpedantic)
    foreach(test wire timers discovery storing repair lifetime lossy)
        add_test(NAME rpl_${test} COMMAND rpl_tests ${test})
    endforeach()

    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME rpl_ui_api
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_smoke.py
                $<TARGET_FILE:rpl_sim>)
    set_tests_properties(rpl_ui_api PROPERTIES TIMEOUT 20)
endif()
