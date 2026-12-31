cmake_minimum_required(VERSION 3.26)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (NOT DEFINED CMAKE_BUILD_TYPE AND NOT DEFINED ENV{CMAKE_BUILD_TYPE})
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type")
endif ()

project(susanoo VERSION 1.0.0 LANGUAGES CXX)

include(FetchContent)

set(DUSK_HOST "https://github.com")
set(DUSK_REPO_ORG "TwilitRealm")
set(DUSK_REPO_NAME "dusklight.git")

FetchContent_Declare(
    dusklight
    GIT_REPOSITORY "${DUSK_HOST}/${DUSK_REPO_ORG}/${DUSK_REPO_NAME}"
    GIT_TAG main
    GIT_SHALLOW TRUE
)

FetchContent_GetProperties(dusklight)
if(NOT dusklight_POPULATED)
    FetchContent_Populate(dusklight)
endif()

set(DUSKLIGHT_DIR "${dusklight_SOURCE_DIR}")
include(${dusklight_SOURCE_DIR}/cmake/GameABIConfig.cmake)
include(${dusklight_SOURCE_DIR}/cmake/ModSDK.cmake)

configure_file(mod.json.in ${CMAKE_CURRENT_BINARY_DIR}/mod.json @ONLY NEWLINE_STYLE LF)

add_mod(susanoo
    FEATURES game fmt
    SOURCES src/mod.cpp
    MOD_JSON ${CMAKE_CURRENT_BINARY_DIR}/mod.json
    RES_DIR overlay
)

target_include_directories(susanoo PRIVATE
    "${dusklight_SOURCE_DIR}/include"
    "${dusklight_SOURCE_DIR}/src"
    "${dusklight_SOURCE_DIR}/libs/JSystem/include"
    "${dusklight_SOURCE_DIR}/extern/aurora/include"
)
