# viewer_bench：对比"重构前（legacy_obj.cpp 里原样保留的旧解析器 / CPU 重采样）"
# 与"重构后（新 OBJ 解析器 / GPU 烘焙 / glGenerateMipmap / 按尺寸解码缩略图）"的耗时，
# 并把 GPU 烘焙的 cubemap 读回来与 CPU 版逐像素比对。用法见 bench.cpp 文件头。
add_executable(viewer_bench
    bench.cpp
    legacy_obj.h
    legacy_obj.cpp
)

target_link_libraries(viewer_bench PRIVATE viewer_core)
if(WIN32)
    target_link_libraries(viewer_bench PRIVATE opengl32) # 只为了 glGetString 打印显卡名
elseif(TARGET OpenGL::GL)
    target_link_libraries(viewer_bench PRIVATE OpenGL::GL)
endif()
viewer3d_set_output(viewer_bench)
viewer3d_set_warnings(viewer_bench)
set_target_properties(viewer_bench PROPERTIES FOLDER "tools")
add_dependencies(viewer_bench viewer3d_runtime)
viewer3d_deploy(viewer_bench)
