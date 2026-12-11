cmake_minimum_required(VERSION 3.21)
project(edge    VERSION 0.1.0
                DESCRIPTION "lingmu edge"
                LANGUAGES C CXX)

include(FetchContent)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# 关闭测试
option(BUILD_TESTING OFF)
# 显示 FetchContent 的下载进度
option(FETCHCONTENT_QUIET OFF)

# Git 需要支持部分克隆和稀疏检出
find_package(Git 2.25 REQUIRED)

# 浅克隆指定分支/标签
function(FetchContent_LightWeight)
    cmake_parse_arguments(
        arg                                    # 变量前缀
        "unavailable"                          # 布尔开关
        "name;git_repository;git_tag_or_branch" # 单值关键字
        ""                                     # 多值关键字
        ${ARGN}
    )
    FetchContent_Declare(${arg_name}
        DOWNLOAD_COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --single-branch -b ${arg_git_tag_or_branch} ${arg_git_repository} <SOURCE_DIR>
        EXCLUDE_FROM_ALL
    )
    if(NOT ${arg_unavailable})
        FetchContent_MakeAvailable(${arg_name})
    endif()
endfunction()

FetchContent_LightWeight(
    name                spdlog
    git_repository      https://github.com/gabime/spdlog.git
    git_tag_or_branch   v1.16.0
)

# if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/json/CMakeLists.txt")
#     message(FATAL_ERROR
#         "Missing third_party/json. "
#         "Run: git submodule update --init --recursive")
# endif()
# set(JSON_BuildTests OFF CACHE BOOL "Build nlohmann/json tests")
# set(JSON_Install OFF CACHE BOOL "Install nlohmann/json")
# add_subdirectory(third_party/json EXCLUDE_FROM_ALL)

FetchContent_LightWeight(
    name                json
    git_repository      https://github.com/nlohmann/json.git
    git_tag_or_branch   v3.12.0
)

# if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpp/CMakeLists.txt")
#     message(FATAL_ERROR
#         "Missing third_party/mpp. Run: git submodule update --init --recursive")
# endif()
# set(BUILD_TEST OFF CACHE BOOL "Build Rockchip MPP tests" FORCE)
# add_subdirectory(third_party/mpp EXCLUDE_FROM_ALL)

FetchContent_LightWeight(
    name                mpp
    git_repository      https://github.com/rockchip-linux/mpp.git
    git_tag_or_branch   1.1.0
)
# mpp 的作者没有把库的头文件目录设置为公开, 因此这里手动添加
FetchContent_GetProperties(mpp)
target_include_directories(rockchip_mpp INTERFACE
    "$<BUILD_INTERFACE:${mpp_SOURCE_DIR}/inc>"
)
# set_target_properties(rockchip_vpu EXCLUDE_FROM_ALL TRUE)

# add_library(RGA::RGA SHARED IMPORTED)
# set(RGA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/librga")
# set_target_properties(RGA::RGA PROPERTIES
#     IMPORTED_LOCATION
#         "${RGA_ROOT}/libs/Linux/gcc-aarch64/librga.so"
#     INTERFACE_INCLUDE_DIRECTORIES
#         "${RGA_ROOT}/include"
# )

FetchContent_LightWeight(
    name                librga
    git_repository      https://github.com/airockchip/librga.git
    git_tag_or_branch   v1.10.0
)
# librga 是个预编译仓库, 需要手动根据其提供的变量组成 target
add_library(Librga::Librga SHARED IMPORTED)
FetchContent_GetProperties(librga)
set_target_properties(Librga::Librga PROPERTIES
    IMPORTED_LOCATION "${librga_SOURCE_DIR}/libs/Linux/gcc-aarch64/librga.so"
    INTERFACE_INCLUDE_DIRECTORIES "${librga_SOURCE_DIR}/include"
)

# add_library(RKNN::Runtime SHARED IMPORTED)
# set(RKNN_ROOT
#     "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rknn-toolkit2/rknpu2"
# )
# set(RKNN_RUNTIME_DIR "${RKNN_ROOT}/runtime/Linux/librknn_api")
# set_target_properties(RKNN::Runtime PROPERTIES
#     IMPORTED_LOCATION
#         "${RKNN_RUNTIME_DIR}/aarch64/librknnrt.so"
#     INTERFACE_INCLUDE_DIRECTORIES
#         "${RKNN_RUNTIME_DIR}/include"
# )


# rknn-toolkit2 是个预编译仓库, 需要使用部分克隆和稀疏检出
FetchContent_Declare(rknn_toolkit2
    SOURCE_DIR "${FETCHCONTENT_BASE_DIR}/rknn-src"
    DOWNLOAD_COMMAND
        "${GIT_EXECUTABLE}" clone
            -b v2.5.0 --depth 1 --filter=blob:none --sparse
            https://github.com/airockchip/rknn-toolkit2.git <SOURCE_DIR>
    PATCH_COMMAND
        "${GIT_EXECUTABLE}" -C <SOURCE_DIR> sparse-checkout set
            rknpu2/runtime/Linux/librknn_api/include
            rknpu2/runtime/Linux/librknn_api/aarch64
)

FetchContent_MakeAvailable(rknn_toolkit2)
set(RKNN_ROOT "${rknn_toolkit2_SOURCE_DIR}/rknpu2")
add_library(Rknpu2::Runtime SHARED IMPORTED)
set_target_properties(Rknpu2::Runtime
    PROPERTIES
        IMPORTED_LOCATION             "${rknn_toolkit2_SOURCE_DIR}/rknpu2/runtime/Linux/librknn_api/aarch64/librknnrt.so"
        INTERFACE_INCLUDE_DIRECTORIES "${rknn_toolkit2_SOURCE_DIR}/rknpu2/runtime/Linux/librknn_api/include"
)

# foreach(dependency IN ITEMS
#     libdatachannel
#     libdatachannel/deps/plog
#     libdatachannel/deps/usrsctp
#     libdatachannel/deps/libsrtp
#     libdatachannel/deps/libjuice
# )
#     if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${dependency}/CMakeLists.txt")
#         message(FATAL_ERROR
#             "Missing third_party/${dependency}. "
#             "Run: git submodule update --init --recursive")
#     endif()
# endforeach()
# set(NO_MEDIA OFF CACHE BOOL "Enable libdatachannel media transport" FORCE)
# set(NO_WEBSOCKET OFF CACHE BOOL "Enable libdatachannel WebSocket support" FORCE)
# set(NO_EXAMPLES ON CACHE BOOL "Disable libdatachannel examples" FORCE)
# set(NO_TESTS ON CACHE BOOL "Disable libdatachannel and libjuice tests" FORCE)
# set(LIBSRTP_TEST_APPS OFF CACHE BOOL "Disable libSRTP test applications" FORCE)
# add_subdirectory(third_party/libdatachannel EXCLUDE_FROM_ALL)

# 优先尝试已安装的 libdatachannel
find_package(LibDataChannel QUIET)
if(NOT LibDataChannel_FOUND)
    # 如果没有安装, 则从 GitHub 上下载源码并编译
    message(STATUS "LibDataChannel not found, fetching from GitHub...")
    FetchContent_LightWeight(
        name                libdatachannel
        git_repository      https://github.com/paullouisageneau/libdatachannel.git
        git_tag_or_branch   v0.24.0
        unavailable         TRUE
    )
    # 拉取仓库
    FetchContent_Populate(libdatachannel) # FetchContent_Populate 会把依赖名转为小写, 所以无论上面起的名字是驼峰还是全大写, 下面只能用小写
    # 初始化子模块
    execute_process(
        COMMAND ${GIT_EXECUTABLE} submodule update --init --recursive
        WORKING_DIRECTORY ${libdatachannel_SOURCE_DIR}
        RESULT_VARIABLE res
    )
    if(NOT res EQUAL 0)
        message(FATAL_ERROR "Failed to initialize LibDataChannel submodules")
    endif()
    set(NO_EXAMPLES ON) # 启用示例会导致引入别的依赖
    set(NO_TESTS ON)
    add_subdirectory("${libdatachannel_SOURCE_DIR}" "${libdatachannel_BINARY_DIR}")
endif()

add_library(third_libraries INTERFACE)
target_link_libraries(third_libraries INTERFACE
    spdlog::spdlog
    nlohmann_json::nlohmann_json
    rockchip_mpp
    Librga::Librga
    Rknpu2::Runtime
    LibDataChannel::LibDataChannel
)

add_library(edge_core STATIC
    src/CamFrame.cpp
    src/RtpPacket.cpp
    src/auto_control_strategy.cpp
    src/buffer_monitor.cpp
    src/camera.cpp
    src/capture_module.cpp
    src/config.cpp
    src/connection_signaling_server.cpp
    src/control_context.cpp
    src/control_math.cpp
    src/controller_module.cpp
    src/detector_module.cpp
    src/encoder_module.cpp
    src/gimbal.cpp
    src/inference.cpp
    src/logging.cpp
    src/manual_control_command.cpp
    src/manual_control_strategy.cpp
    src/mpp_encoder.cpp
    src/parameter_protocol.cpp
    src/peer_connection.cpp
    src/rtcp_reporter.cpp
    src/server_module.cpp
)
target_include_directories(edge_core PUBLIC src)
target_link_libraries(edge_core PRIVATE third_libraries)

add_executable(edge src/main.cpp)
target_link_libraries(edge PRIVATE edge_core third_libraries)

include(CTest)
if(BUILD_TESTING)
    file(GLOB EDGE_TEST_SOURCES CONFIGURE_DEPENDS "tests/*_test.cpp")
    foreach(source IN LISTS EDGE_TEST_SOURCES)
        get_filename_component(test_name "${source}" NAME_WE)
        add_executable(${test_name} "${source}")
        target_link_libraries(${test_name} PRIVATE edge_core util)
        target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 45)
    endforeach()
    if(TEST rtp_packet_pool_test)
        set_tests_properties(rtp_packet_pool_test PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
