cmake_minimum_required(VERSION 3.21)
project(lingmu VERSION 0.1.0 LANGUAGES C CXX)

# 在使用 third_party 前确保子模块（含嵌套子模块）已初始化。
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/EnsureSubmodules.cmake)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(CycloneDDS 11.0.1 EXACT CONFIG REQUIRED)
find_package(CycloneDDS-CXX 11.0.1 EXACT CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_package(spdlog CONFIG REQUIRED)

add_library(lingmu_logging STATIC src/common/logging.cpp)
target_include_directories(lingmu_logging PUBLIC src/common)
target_link_libraries(lingmu_logging PUBLIC spdlog::spdlog)
target_compile_options(lingmu_logging PRIVATE -Wall -Wextra -Wpedantic)

idlcxx_generate(
    TARGET lingmu_messages
    FILES
        interfaces/DetectionResult.idl
        interfaces/FrameDescriptor.idl
)

add_library(shared_frame_buffer STATIC src/common/shared_frame_buffer.cpp)
target_include_directories(shared_frame_buffer PUBLIC src/common)
target_link_libraries(shared_frame_buffer
    PUBLIC lingmu_messages CycloneDDS-CXX::ddscxx
    PRIVATE lingmu_logging Threads::Threads rt
)
target_compile_options(shared_frame_buffer PRIVATE -Wall -Wextra -Wpedantic)

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/json/CMakeLists.txt")
    message(FATAL_ERROR
        "Missing third_party/json. "
        "Run: git submodule update --init --recursive")
endif()
set(JSON_BuildTests OFF CACHE BOOL "Build nlohmann/json tests")
set(JSON_Install OFF CACHE BOOL "Install nlohmann/json")
add_subdirectory(third_party/json EXCLUDE_FROM_ALL)

add_library(lingmu_config_json STATIC src/common/config_json.cpp)
target_include_directories(lingmu_config_json PUBLIC src/common)
target_link_libraries(lingmu_config_json PUBLIC nlohmann_json::nlohmann_json)
target_compile_options(lingmu_config_json PRIVATE -Wall -Wextra -Wpedantic)

file(GLOB CONTROLLER_SOURCES CONFIGURE_DEPENDS "src/controller/*.cpp")
list(FILTER CONTROLLER_SOURCES EXCLUDE REGEX "/main\\.cpp$")
add_library(lingmu_controller STATIC ${CONTROLLER_SOURCES})
target_include_directories(lingmu_controller PUBLIC src/controller)
target_link_libraries(lingmu_controller PUBLIC
    lingmu_messages
    CycloneDDS-CXX::ddscxx
    nlohmann_json::nlohmann_json
    lingmu_logging
    lingmu_config_json
    Threads::Threads
)
target_compile_options(lingmu_controller PRIVATE -Wall -Wextra -Wpedantic)

add_executable(controller src/controller/main.cpp)
target_link_libraries(controller PRIVATE lingmu_controller)
target_compile_options(controller PRIVATE -Wall -Wextra -Wpedantic)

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

add_library(rga_unit STATIC src/common/rga_unit.cpp)
target_include_directories(rga_unit PUBLIC src/common)
target_link_libraries(rga_unit PUBLIC RGA::RGA PRIVATE lingmu_logging)
target_compile_options(rga_unit PRIVATE -Wall -Wextra -Wpedantic)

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

add_executable(detector)
file(GLOB DETECTOR_SOURCES CONFIGURE_DEPENDS "src/detector/*.cpp")
target_sources(detector PRIVATE ${DETECTOR_SOURCES})
target_include_directories(detector SYSTEM PRIVATE
    "${RKNN_ROOT}/examples/3rdparty/stb"
)
target_link_libraries(detector PRIVATE
    lingmu_logging
    RKNN::Runtime
    rga_unit
    nlohmann_json::nlohmann_json
    lingmu_config_json
    lingmu_messages
    shared_frame_buffer
    CycloneDDS-CXX::ddscxx
)
target_compile_options(detector PRIVATE -Wall -Wextra -Wpedantic)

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

add_library(lingmu_signaling STATIC src/common/signaling_server.cpp)
target_include_directories(lingmu_signaling PUBLIC src/common)
target_link_libraries(lingmu_signaling
    PUBLIC LibDataChannel::LibDataChannel nlohmann_json::nlohmann_json
    PRIVATE spdlog::spdlog
)
target_compile_options(lingmu_signaling PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(lingmu_controller PUBLIC lingmu_signaling LibDataChannel::LibDataChannel)

add_library(lingmu_time_sync STATIC src/common/time_sync_channel.cpp)
target_include_directories(lingmu_time_sync PUBLIC src/common)
target_link_libraries(lingmu_time_sync PUBLIC LibDataChannel::LibDataChannel)
target_compile_options(lingmu_time_sync PRIVATE -Wall -Wextra -Wpedantic)

add_executable(video)
file(GLOB VIDEO_SOURCES CONFIGURE_DEPENDS "src/video/*.cpp")
target_sources(video PRIVATE ${VIDEO_SOURCES})
target_include_directories(video SYSTEM PRIVATE third_party/mpp/inc)
target_link_libraries(video PRIVATE
    lingmu_logging
    nlohmann_json::nlohmann_json
    lingmu_config_json
    lingmu_signaling
    lingmu_time_sync
    rockchip_mpp
    rga_unit
    shared_frame_buffer
    CycloneDDS-CXX::ddscxx
    LibDataChannel::LibDataChannel
)
set_target_properties(video PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(video PRIVATE -Wall -Wextra -Wpedantic)

add_executable(edge src/launcher/main.cpp src/launcher/supervisor.cpp)
target_include_directories(edge PRIVATE src/launcher)
target_link_libraries(edge PRIVATE lingmu_logging)
target_compile_options(edge PRIVATE -Wall -Wextra -Wpedantic)

include(CTest)
if(BUILD_TESTING)
    add_executable(controller_config_test
        tests/controller_config_test.cpp
        src/controller/config.cpp
        src/controller/control_math.cpp
        src/controller/gimbal.cpp
        src/controller/parameter_protocol.cpp
    )
    target_include_directories(controller_config_test PRIVATE src/controller)
    target_link_libraries(controller_config_test PRIVATE
        lingmu_messages CycloneDDS-CXX::ddscxx
        lingmu_config_json lingmu_logging Threads::Threads
    )
    target_compile_options(controller_config_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME controller_config COMMAND controller_config_test "${CMAKE_CURRENT_SOURCE_DIR}/config/edge.json")
    set_tests_properties(controller_config PROPERTIES TIMEOUT 10)

    add_executable(controller_strategy_test
        tests/controller_strategy_test.cpp
    )
    target_link_libraries(controller_strategy_test PRIVATE lingmu_controller util)
    target_compile_options(controller_strategy_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME controller_strategy COMMAND controller_strategy_test)
    set_tests_properties(controller_strategy PROPERTIES TIMEOUT 60)

    add_executable(controller_context_test tests/controller_context_test.cpp)
    target_link_libraries(controller_context_test PRIVATE lingmu_controller)
    target_compile_options(controller_context_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME controller_context COMMAND controller_context_test)
    set_tests_properties(controller_context PROPERTIES TIMEOUT 10)

    add_executable(controller_parameters_test tests/controller_parameters_test.cpp)
    target_link_libraries(controller_parameters_test PRIVATE lingmu_controller)
    target_compile_options(controller_parameters_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME controller_parameters COMMAND controller_parameters_test)
    set_tests_properties(controller_parameters PROPERTIES TIMEOUT 15)

    add_executable(parameter_protocol_test tests/parameter_protocol_test.cpp)
    target_link_libraries(parameter_protocol_test PRIVATE lingmu_controller)
    target_compile_options(parameter_protocol_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME parameter_protocol COMMAND parameter_protocol_test)
    set_tests_properties(parameter_protocol PROPERTIES TIMEOUT 10)

    add_executable(controller_signaling_server_test
        tests/controller_signaling_server_test.cpp
    )
    target_link_libraries(controller_signaling_server_test PRIVATE lingmu_controller)
    target_compile_options(controller_signaling_server_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME controller_signaling_server COMMAND controller_signaling_server_test)
    set_tests_properties(controller_signaling_server PROPERTIES TIMEOUT 30)

    add_executable(dds_detection_subscriber_test
        tests/dds_detection_subscriber_test.cpp
    )
    target_link_libraries(dds_detection_subscriber_test PRIVATE lingmu_controller)
    target_compile_options(dds_detection_subscriber_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME dds_detection_subscriber COMMAND dds_detection_subscriber_test)
    set_tests_properties(dds_detection_subscriber PROPERTIES TIMEOUT 20)

    add_executable(video_signaling_server_test
        tests/video_signaling_server_test.cpp
        src/video/peer_connection.cpp
    )
    target_include_directories(video_signaling_server_test PRIVATE src/video)
    target_link_libraries(video_signaling_server_test PRIVATE
        lingmu_signaling
        lingmu_time_sync
        nlohmann_json::nlohmann_json
        LibDataChannel::LibDataChannel
        spdlog::spdlog
        Threads::Threads
    )
    target_compile_options(video_signaling_server_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME video_signaling_server COMMAND video_signaling_server_test)
    set_tests_properties(video_signaling_server PROPERTIES TIMEOUT 30)

    add_executable(gimbal_serial_test
        tests/gimbal_serial_test.cpp
        src/controller/gimbal.cpp
    )
    target_include_directories(gimbal_serial_test PRIVATE src/controller)
    target_link_libraries(gimbal_serial_test PRIVATE lingmu_logging Threads::Threads util)
    target_compile_options(gimbal_serial_test PRIVATE -Wall -Wextra -Wpedantic)
    # 单例在一个进程内只初始化一次，各场景用独立进程隔离配置和生命周期。
    foreach(case targets callbacks framing reconnect concurrent singleton static_exit)
        add_test(NAME gimbal_serial_${case} COMMAND gimbal_serial_test ${case})
        set_tests_properties(gimbal_serial_${case} PROPERTIES TIMEOUT 10)
    endforeach()
    set_tests_properties(gimbal_serial_static_exit PROPERTIES
        PASS_REGULAR_EXPRESSION "Gimbal static destruction verified")

    add_executable(shared_frame_buffer_test tests/shared_frame_buffer_test.cpp)
    target_link_libraries(shared_frame_buffer_test PRIVATE
        shared_frame_buffer lingmu_logging
    )
    target_compile_options(shared_frame_buffer_test PRIVATE
        -Wall -Wextra -Wpedantic
    )
    add_test(NAME shared_frame_buffer COMMAND shared_frame_buffer_test)
    set_tests_properties(shared_frame_buffer PROPERTIES TIMEOUT 30)

    add_executable(yolov8_postprocess_test
        tests/yolov8_postprocess_test.cpp
        src/detector/yolov8_postprocess.cpp
    )
    target_include_directories(yolov8_postprocess_test PRIVATE
        src/detector src/common
    )
    target_link_libraries(yolov8_postprocess_test PRIVATE
        RKNN::Runtime lingmu_logging
    )
    target_compile_options(yolov8_postprocess_test PRIVATE
        -Wall -Wextra -Wpedantic
    )
    add_test(NAME yolov8_postprocess COMMAND yolov8_postprocess_test)

    add_executable(launcher_test tests/launcher_test.cpp src/launcher/supervisor.cpp)
    target_include_directories(launcher_test PRIVATE src/launcher)
    target_link_libraries(launcher_test PRIVATE lingmu_logging)
    target_compile_options(launcher_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME launcher COMMAND launcher_test)
    set_tests_properties(launcher PROPERTIES TIMEOUT 30)
endif()
