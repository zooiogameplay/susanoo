cmake_minimum_required(VERSION 3.25)
project(susanoo CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DUSKLIGHT_VERSION "v2.0.4")
set(DUSKLIGHT_REPO "encounter/dusklight.git")

include(FetchContent)
FetchContent_Declare(
    dusklight
    GIT_REPOSITORY "https://github.com{DUSKLIGHT_REPO}"
    GIT_TAG ${DUSKLIGHT_VERSION}
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/dusklight"
)
FetchContent_MakeAvailable(dusklight)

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
