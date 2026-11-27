# 第三方库（源码随仓库分发，离线可构建）
# - imgui  v1.93.0 (MIT)   : 编辑器叠加 UI，含 OpenGL3 后端（自带 GL loader，不依赖 glad/GLEW）
# - cgltf  v1.15   (MIT)   : 单头文件 glTF 2.0 解析器

add_library(imgui STATIC
    imgui/imgui.cpp
    imgui/imgui_draw.cpp
    imgui/imgui_tables.cpp
    imgui/imgui_widgets.cpp
    imgui/imgui_demo.cpp
    imgui/backends/imgui_impl_opengl3.cpp
)
# imgui 静态库会被链进共享库 viewer_core，Linux 下必须开启 PIC
set_target_properties(imgui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(imgui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/backends)
if(MSVC)
    target_compile_options(imgui PRIVATE /W0)
else()
    target_compile_options(imgui PRIVATE -w)
endif()

add_library(cgltf INTERFACE)
target_include_directories(cgltf INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/cgltf)