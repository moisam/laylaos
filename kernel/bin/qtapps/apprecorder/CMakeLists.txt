cmake_minimum_required(VERSION 3.16)
project(apprecorder VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 COMPONENTS Core Widgets Multimedia REQUIRED)

set(SOURCES
    main.cpp
    audiorecorder.cpp
    audiorecorder.h
)

add_executable(apprecorder ${SOURCES})

target_link_libraries(apprecorder PRIVATE
    Qt6::Core
    Qt6::Widgets
    Qt6::Multimedia
)

