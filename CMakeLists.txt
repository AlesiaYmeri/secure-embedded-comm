cmake_minimum_required(VERSION 3.16)
project(secure_embedded_comm C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)   # benchmarks must use -O2 (Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)    # only the tests use threads

# --- drivers: virtual UART (Phase 1). Phase 2 will add uart_hw.c ---
add_library(drivers STATIC drivers/uart_virtual.c)
target_include_directories(drivers PUBLIC drivers)
if(WIN32)
  target_link_libraries(drivers PUBLIC ws2_32)
endif()

# --- tests ---
enable_testing()
add_executable(test_uart tests/test_uart.c)
target_link_libraries(test_uart PRIVATE drivers Threads::Threads)
add_test(NAME test_uart COMMAND test_uart)