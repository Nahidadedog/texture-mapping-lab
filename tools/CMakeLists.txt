# tools/：开发期辅助工具，不参与程序运行。
#   bench —— 重构前后性能对比 + GPU cubemap 烘焙正确性校验（控制台程序，输出到 bin/）
option(VIEWER3D_BUILD_TOOLS "构建 tools/ 下的开发期工具（viewer_bench）" ON)
if(VIEWER3D_BUILD_TOOLS)
    add_subdirectory(bench)
endif()
