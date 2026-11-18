cmake_minimum_required(VERSION 3.21)
project(lingmu VERSION 0.1.0 LANGUAGES C CXX)

# 在使用 third_party 前确保子模块（含嵌套子模块）已初始化。
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/EnsureSubmodules.cmake)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(spdlog CONFIG REQUIRED)


if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/json/CMakeLists.txt")
    message(FATAL_ERROR
        "Missing third_party/json. "
        "Run: git submodule update --init --recursive")
endif()
set(JSON_BuildTests OFF CACHE BOOL "Build nlohmann/json tests")
set(JSON_Install OFF CACHE BOOL "Install nlohmann/json")
add_subdirectory(third_party/json EXCLUDE_FROM_ALL)


if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpp/CMakeLists.txt")
    message(FATAL_ERROR
        "Missing third_party/mpp. Run: git submodule update --init --recursive")
endif()
set(BUILD_TEST OFF CACHE BOOL "Build Rockchip MPP tests" FORCE)
add_subdirectory(third_party/mpp EXCLUDE_FROM_ALL)

add_library(RGA::RGA SHARED IMPORTED)
set(RGA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/librga")
set_target_properties(RGA::RGA PROPERTIES
    IMPORTED_LOCATION
        "${RGA_ROOT}/libs/Linux/gcc-aarch64/librga.so"
    INTERFACE_INCLUDE_DIRECTORIES
        "${RGA_ROOT}/include"
)


add_library(RKNN::Runtime SHARED IMPORTED)
set(RKNN_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rknn-toolkit2/rknpu2"
)
set(RKNN_RUNTIME_DIR "${RKNN_ROOT}/runtime/Linux/librknn_api")
set_target_properties(RKNN::Runtime PROPERTIES
    IMPORTED_LOCATION
        "${RKNN_RUNTIME_DIR}/aarch64/librknnrt.so"
    INTERFACE_INCLUDE_DIRECTORIES
        "${RKNN_RUNTIME_DIR}/include"
)


foreach(dependency IN ITEMS
    libdatachannel
    libdatachannel/deps/plog
    libdatachannel/deps/usrsctp
    libdatachannel/deps/libsrtp
    libdatachannel/deps/libjuice
)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${dependency}/CMakeLists.txt")
        message(FATAL_ERROR
            "Missing third_party/${dependency}. "
            "Run: git submodule update --init --recursive")
    endif()
endforeach()
set(NO_MEDIA OFF CACHE BOOL "Enable libdatachannel media transport" FORCE)
set(NO_WEBSOCKET OFF CACHE BOOL "Enable libdatachannel WebSocket support" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "Disable libdatachannel examples" FORCE)
set(NO_TESTS ON CACHE BOOL "Disable libdatachannel and libjuice tests" FORCE)
set(LIBSRTP_TEST_APPS OFF CACHE BOOL "Disable libSRTP test applications" FORCE)
add_subdirectory(third_party/libdatachannel EXCLUDE_FROM_ALL)


file(GLOB EDGE_SOURCES CONFIGURE_DEPENDS "src/*.cpp")
list(REMOVE_ITEM EDGE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
add_library(lingmu_core STATIC ${EDGE_SOURCES})
target_include_directories(lingmu_core PUBLIC src)
target_include_directories(lingmu_core SYSTEM PUBLIC third_party/mpp/inc)
target_include_directories(lingmu_core SYSTEM PRIVATE "${RKNN_ROOT}/examples/3rdparty/stb")
target_link_libraries(lingmu_core PUBLIC
    Threads::Threads spdlog::spdlog nlohmann_json::nlohmann_json
    LibDataChannel::LibDataChannel rockchip_mpp RGA::RGA RKNN::Runtime
)
target_compile_options(lingmu_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(edge src/main.cpp)
target_link_libraries(edge PRIVATE lingmu_core)
target_compile_options(edge PRIVATE -Wall -Wextra -Wpedantic)

include(CTest)
if(BUILD_TESTING)
    file(GLOB EDGE_TEST_SOURCES CONFIGURE_DEPENDS "tests/*_test.cpp")
    foreach(source IN LISTS EDGE_TEST_SOURCES)
        get_filename_component(test_name "${source}" NAME_WE)
        add_executable(${test_name} "${source}")
        target_link_libraries(${test_name} PRIVATE lingmu_core util)
        target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)
        if(test_name STREQUAL "gimbal_serial_test")
            foreach(case shutdown startup crc malformed noise partial heart_timeout target_timeout disconnect fault command_timeout receive_error reset)
                add_test(NAME gimbal_serial_${case} COMMAND ${test_name} ${case})
                set_tests_properties(gimbal_serial_${case} PROPERTIES TIMEOUT 10)
            endforeach()
        elseif(test_name STREQUAL "controller_config_test")
            add_test(NAME ${test_name} COMMAND ${test_name} "${CMAKE_CURRENT_SOURCE_DIR}/config/edge.json")
        else()
            add_test(NAME ${test_name} COMMAND ${test_name})
        endif()
        if(NOT test_name STREQUAL "gimbal_serial_test")
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 45)
        endif()
    endforeach()
endif()
