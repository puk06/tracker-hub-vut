cmake_minimum_required(VERSION 3.20)
project(tracker-hub-vut VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(nlohmann_json REQUIRED)
find_package(Threads REQUIRED)

set(ULTIMATE_TRACKER_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../vive-ultimate-tracker-sdk"
    CACHE PATH "Path to the VIVE Ultimate Tracker SDK")

if (NOT EXISTS "${ULTIMATE_TRACKER_SDK_DIR}/include/ultimate_tracker.h")
    message(FATAL_ERROR
        "VIVE Ultimate Tracker SDK not found at ${ULTIMATE_TRACKER_SDK_DIR}. "
        "Set -DULTIMATE_TRACKER_SDK_DIR=/path/to/vive-ultimate-tracker-sdk")
endif()

if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)")
    set(VUT_ARCH arm64)
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)")
    set(VUT_ARCH x64)
else()
    message(FATAL_ERROR "Unsupported architecture: ${CMAKE_SYSTEM_PROCESSOR}")
endif()

set(ULTIMATE_TRACKER_LIBRARY
    "${ULTIMATE_TRACKER_SDK_DIR}/bin/linux/${VUT_ARCH}/libultimate-tracker.so")

if (NOT EXISTS "${ULTIMATE_TRACKER_LIBRARY}")
    message(FATAL_ERROR "VIVE Ultimate Tracker library not found at ${ULTIMATE_TRACKER_LIBRARY}")
endif()

add_library(ultimate-tracker SHARED IMPORTED)
set_target_properties(ultimate-tracker PROPERTIES
    IMPORTED_LOCATION "${ULTIMATE_TRACKER_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${ULTIMATE_TRACKER_SDK_DIR}/include")

add_executable(tracker-hub-vut
    src/main.cpp
    src/backend_client.cpp
    src/vut_source.cpp
    src/tracker_hub_protocol.cpp)

target_include_directories(tracker-hub-vut PRIVATE src)
target_link_libraries(tracker-hub-vut PRIVATE
    ultimate-tracker
    nlohmann_json::nlohmann_json
    Threads::Threads)

target_compile_features(tracker-hub-vut PRIVATE cxx_std_20)
target_compile_options(tracker-hub-vut PRIVATE
    -Wall -Wextra -Wno-missing-field-initializers -Wno-array-bounds)

set_target_properties(tracker-hub-vut PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN")

add_custom_command(TARGET tracker-hub-vut POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ULTIMATE_TRACKER_LIBRARY}"
        "$<TARGET_FILE_DIR:tracker-hub-vut>"
    COMMENT "Copying the VIVE Ultimate Tracker SDK library next to the executable")

install(TARGETS tracker-hub-vut RUNTIME DESTINATION bin)
