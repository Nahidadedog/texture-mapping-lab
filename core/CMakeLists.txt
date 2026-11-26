# ============================================================
# 内核库 viewer_core（DLL）
#
# 分层（依赖方向只能自上而下）：
#   abi      —— 插件 ABI 契约：PluginInterface / ViewerContext（不依赖 Widgets 实现）
#   model    —— 纯数据：OBJ 网格 / glTF 场景解析（不依赖 OpenGL，可在工作线程运行）
#   render   —— OpenGL 渲染层：着色器工厂 / GPU 网格 / 天空盒 / 纹理 / 立方体贴图烘焙 /
#               场景渲染器（PBR + 阴影）/ 帧耗时分析 / 轨道相机 / 主视口
#   editor   —— ImGui 粘合层 + 场景编辑器（编辑状态与 sidecar 持久化）
#   shell    —— 应用外壳：主窗口、插件宿主
#
# 插件只需要 abi + render 的公共头；model/editor/shell 是内核内部实现。
# ============================================================
add_library(viewer_core SHARED
    viewer_core_global.h

    abi/PluginInterface.h
    abi/ViewerContext.h
    abi/ViewerContext.cpp
    common/Async.h

    model/Mesh.h
    model/Mesh.cpp
    model/GltfScene.h
    model/GltfScene.cpp

    render/Primitives.h
    render/TextureFilter.h
    render/TextureFilter.cpp
    render/GlProgram.h
    render/GlProgram.cpp
    render/GlMesh.h
    render/GlMesh.cpp
    render/GlTexture.h
    render/GlTexture.cpp
    render/Skybox.h
    render/Skybox.cpp
    render/CubeMapBaker.h
    render/CubeMapBaker.cpp
    render/Camera.h
    render/Camera.cpp
    render/FrameProfiler.h
    render/FrameProfiler.cpp
    render/GlScene.h
    render/GlScene.cpp
    render/SceneShaders.h
    render/SceneShaders.cpp
    render/ShadowMap.h
    render/ShadowMap.cpp
    render/SceneRenderer.h
    render/SceneRenderer.cpp
    render/GLViewport.h
    render/GLViewport.cpp

    editor/ImGuiLayer.h
    editor/ImGuiLayer.cpp
    editor/SceneEditor.h
    editor/SceneEditor.cpp

    shell/MainWindow.h
    shell/MainWindow.cpp
    shell/PluginManager.h
    shell/PluginManager.cpp
)

# 同时把子目录加入 include 路径：
#   - 新代码可以写 #include "render/GlMesh.h"（语义清晰）
#   - 老代码/外部插件写 #include "GlMesh.h" 依然可用（兼容扁平 include）
target_include_directories(viewer_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/abi
    ${CMAKE_CURRENT_SOURCE_DIR}/common
    ${CMAKE_CURRENT_SOURCE_DIR}/model
    ${CMAKE_CURRENT_SOURCE_DIR}/render
    ${CMAKE_CURRENT_SOURCE_DIR}/editor
    ${CMAKE_CURRENT_SOURCE_DIR}/shell
)

target_link_libraries(viewer_core PUBLIC Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets)
# ImGui 只被 editor 层使用，不进入 DLL 的公共接口（插件看不到它）
target_link_libraries(viewer_core PRIVATE imgui)
# 构建本 DLL 时把 VIEWER_CORE_EXPORT 展开成 dllexport，使用方则是 dllimport
target_compile_definitions(viewer_core PRIVATE VIEWER_CORE_LIBRARY)

viewer3d_set_output(viewer_core)
viewer3d_set_warnings(viewer_core)
set_target_properties(viewer_core PROPERTIES FOLDER "core")
