cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
file(READ ${CMAKE_CURRENT_LIST_DIR}/../../VERSION VZ80_VERSION)
string(STRIP "${VZ80_VERSION}" VZ80_VERSION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../../VERSION)
idf_build_set_property(COMPILE_DEFINITIONS "-DVZ80_VERSION=\"${VZ80_VERSION}\"" APPEND)
# The app description carries VERSION, not `git describe` ("v1.0.0-dirty"): sdfw.c compares it with the package label.
set(PROJECT_VER "${VZ80_VERSION}")
project(vz80-esp)
