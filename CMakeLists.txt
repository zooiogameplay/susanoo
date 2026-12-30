cmake_minimum_required(VERSION 3.25)
project(susanoo CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_subdirectory(dusklight)

add_mod(my_mod
    SOURCES
        src/mod.cpp
    FEATURES
        game
    MOD_JSON
        "${CMAKE_CURRENT_SOURCE_DIR}/mod.json"
    RES_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/res"
    OUTPUT_NAME
        "susanoo.dusk"
)
