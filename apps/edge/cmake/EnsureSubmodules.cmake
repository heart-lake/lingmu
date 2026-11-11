# 在 configure 阶段确保 Git 子模块已初始化，供顶层 CMakeLists.txt include。
# 通过 include() 纳入时不产生新作用域，CMAKE_CURRENT_SOURCE_DIR 仍指向 edge 工程。

option(EDGE_UPDATE_SUBMODULES "Configure 阶段自动初始化并递归更新 Git 子模块" ON)

if(NOT EDGE_UPDATE_SUBMODULES)
    return()
endif()

execute_process(
    COMMAND git rev-parse --show-toplevel
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE LINGMU_REPO_ROOT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _lingmu_git_root_result
)
if(NOT _lingmu_git_root_result EQUAL 0)
    message(FATAL_ERROR
        "无法定位 Git 仓库根目录（git 未安装或源码不是 git 检出）。"
        "请手动准备 third_party，或使用 -DEDGE_UPDATE_SUBMODULES=OFF 跳过。")
endif()

message(STATUS "Updating git submodules in ${LINGMU_REPO_ROOT}")
execute_process(
    COMMAND git submodule update --init --recursive
    WORKING_DIRECTORY "${LINGMU_REPO_ROOT}"
    RESULT_VARIABLE _lingmu_submodules_result
    ERROR_VARIABLE _lingmu_submodules_error
)
if(NOT _lingmu_submodules_result EQUAL 0)
    message(FATAL_ERROR
        "git submodule update --init --recursive 失败 "
        "(exit ${_lingmu_submodules_result}):\n${_lingmu_submodules_error}")
endif()
