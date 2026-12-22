cmake_minimum_required(VERSION 3.28)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(ThatPacificDriveMod VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The kit sits in external/xtkit unless XTKIT_DIR says where else, as a cache entry or in the environment.
set(XTKIT_DEFAULT "${CMAKE_CURRENT_SOURCE_DIR}/external/xtkit")
if(DEFINED ENV{XTKIT_DIR})
    file(TO_CMAKE_PATH "$ENV{XTKIT_DIR}" XTKIT_DEFAULT)
endif()
set(XTKIT_DIR "${XTKIT_DEFAULT}" CACHE PATH "The xtkit checkout the mod builds on.")
if(NOT EXISTS "${XTKIT_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "xtkit isn't at ${XTKIT_DIR}. Set XTKIT_DIR.")
endif()
add_subdirectory("${XTKIT_DIR}" xtkit)

# The game's paks are zlib packed, and the menu reads its icons out of them.
find_package(ZLIB REQUIRED)

file(GLOB_RECURSE MOD_SOURCES CONFIGURE_DEPENDS src/*.cpp src/*.h)

add_library(ThatPacificDriveMod MODULE ${MOD_SOURCES})
set_target_properties(ThatPacificDriveMod PROPERTIES SUFFIX ".asi")
target_include_directories(ThatPacificDriveMod PRIVATE src)
target_compile_definitions(ThatPacificDriveMod PRIVATE MOD_VERSION="${PROJECT_VERSION}")
# Release keeps a PDB for reading crash reports. It is never shipped.
target_compile_options(ThatPacificDriveMod PRIVATE /W4 /WX /permissive- /utf-8 /MP $<$<CONFIG:Release>:/Zi>)
target_link_options(ThatPacificDriveMod PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
target_link_libraries(ThatPacificDriveMod PRIVATE xtkit::xtkit ZLIB::ZLIB)

# The dev preset turns this on. A release build never has the loader.
option(MOD_HOTLOAD "Build ThatPacificDriveModDev.asi, which reloads the mod in a running game" OFF)
if(MOD_HOTLOAD)
    xtkit_hotload(ThatPacificDriveMod)
endif()
