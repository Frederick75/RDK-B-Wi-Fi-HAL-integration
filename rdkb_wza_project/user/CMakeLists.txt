cmake_minimum_required(VERSION 3.16)
project(rdkb_wifi_hal CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(rdkb_wifi_hal STATIC
  rdkb_wifi_hal.cpp
  rdkb_wifi_hal_cabi.cpp
)

target_include_directories(rdkb_wifi_hal PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

add_executable(rdkb_wifi_hal_daemon rdkb_wifi_hal_daemon.cpp)
target_link_libraries(rdkb_wifi_hal_daemon PRIVATE rdkb_wifi_hal)
