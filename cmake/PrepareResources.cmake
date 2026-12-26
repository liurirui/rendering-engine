cmake_minimum_required(VERSION 3.8...3.10)

# 只由 Windows 工程生成脚本调用。直接配置 CMake 和纯引擎构建都不拉取资源。
if(EXISTS "${BUILD_DIR}/CMakeCache.txt")
    load_cache("${BUILD_DIR}" READ_WITH_PREFIX cached_ BUILD_VIEWER BUILD_TESTING)
    if(DEFINED cached_BUILD_VIEWER AND DEFINED cached_BUILD_TESTING
       AND NOT cached_BUILD_VIEWER AND NOT cached_BUILD_TESTING)
        return()
    endif()
endif()

function(sync_resources)
    if(EXISTS "resources/.git")
        execute_process(COMMAND "${git}" rev-parse --verify :resources
                        RESULT_VARIABLE index_result OUTPUT_VARIABLE expected)
        execute_process(COMMAND "${git}" -C resources rev-parse --verify HEAD
                        RESULT_VARIABLE head_result OUTPUT_VARIABLE current)
        if(NOT index_result EQUAL 0 OR NOT head_result EQUAL 0)
            message(FATAL_ERROR "无法确定资源版本，请检查 git submodule status -- resources。")
        endif()
        if(current STREQUAL expected)
            return()
        endif()

        # 只自动切换干净的游离检出，保留开发者的分支和本地编辑。
        execute_process(COMMAND "${git}" -C resources symbolic-ref --quiet HEAD
                        RESULT_VARIABLE branch_result OUTPUT_QUIET)
        execute_process(COMMAND "${git}" -C resources status --porcelain
                        RESULT_VARIABLE status_result OUTPUT_VARIABLE changes)
        if(NOT branch_result EQUAL 1 OR NOT status_result EQUAL 0 OR changes)
            message(WARNING "资源版本和主仓不同，已保留当前工作区。请确认后自行执行 git submodule update --init -- resources。")
            return()
        endif()
    elseif(EXISTS "${shader}")
        # 手工部署的资源目录不归 Git 管理。
        return()
    endif()

    message(STATUS "正在检出主仓指定的资源版本…")
    execute_process(COMMAND "${git}" submodule update --init --checkout -- resources
                    RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "资源同步失败。请检查上方 Git 错误和网络连接，重试 git submodule update --init -- resources。")
    endif()
endfunction()

set(shader "resources/shaders/default_lit.frag")
find_program(git NAMES git)
if(git AND EXISTS ".git")
    sync_resources()
elseif(NOT EXISTS "${shader}")
    message(FATAL_ERROR "缺少 Viewer 资源。请安装 Git 并使用 git clone 克隆主仓，或手动补齐 resources 目录。")
endif()

if(NOT EXISTS "${shader}")
    message(FATAL_ERROR "缺少 ${shader}，请检查 resources 的检出状态和本地改动。")
endif()
