# ESP32-C6 passive recon firmware (receive/decode only).
cmake_minimum_required(VERSION 3.16)
# pull in the shared protocol component living one level up
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../recon_protocol")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(c6_recon)
