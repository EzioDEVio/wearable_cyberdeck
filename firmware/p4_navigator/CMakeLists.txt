# Cyberdeck P4 Navigator - ESP32-P4 (Guition JC4880P443C) firmware
cmake_minimum_required(VERSION 3.16)
# recon components and the shared P4<->C6 schema live next to this app in firmware/
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../p4_recon_component"
    "${CMAKE_CURRENT_LIST_DIR}/../recon_protocol")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
add_compile_options(-Wno-format -Wno-ignored-qualifiers)
add_compile_definitions(RECON_C6_AUTOFLASH=1)
set(PROJECT_VER "1.1.0")
project(p4_navigator)
