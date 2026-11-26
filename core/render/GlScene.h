#pragma once

#include <QImage>

#include <memory>
#include <vector>

#include "GlMesh.h"
#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;

namespace gltf {
class GltfScene;
struct Sampler;
} // namespace gltf

// glTF 场景的 GPU 资源：每个图元一个 GlMesh，每张贴图一个 GL 纹理。
// 只负责"把 CPU 数据搬到显存"，不负责绘制顺序 / 光照（见 SceneRenderer）。
// 场景的节点变换在 CPU 侧修改，绘制时每帧上传 uModel，因此编辑变换不需要重建 GPU 资源。
class VIEWER_CORE_EXPORT GlScene
{
public:
    // GlMesh 内部是 Qt 的 GL 对象句柄，不可拷贝 / 移动，所以 GpuPrimitive 也只能放在 unique_ptr 里
    struct GpuPrimitive {
        GlMesh mesh;
        int material = -1;
        int vertexCount = 0;
        int triangleCount = 0;
        bool hasTexCoords = false;
    };
    struct GpuMesh {
        std::vector<std::unique_ptr<GpuPrimitive>> primitives;
    };

    GlScene() = default;
    ~GlScene();
    GlScene(const GlScene&) = delete;
    GlScene& operator=(const GlScene&) = delete;

    // 上传整个场景（需要当前 GL 上下文）。失败时 isValid() 为 false
    bool build(QOpenGLFunctions_3_3_Core* gl, gltf::GltfScene* scene);
    // 释放显存；必须在该 GL 上下文仍然 current 时调用
    void destroy(QOpenGLFunctions_3_3_Core* gl);
    bool isValid() const { return !m_meshes.empty(); }

    const std::vector<GpuMesh>& meshes() const { return m_meshes; }
    // 渲染时要 bind() 其中的 GlMesh（VAO 绑定是非 const 操作）
    std::vector<GpuMesh>& meshes() { return m_meshes; }
    unsigned int texture(int index) const;
    // 该贴图是否以 sRGB 内部格式上传（决定着色器里要不要手动做 gamma 解码）
    bool textureIsSrgb(int index) const;

private:
    std::vector<GpuMesh> m_meshes;
    std::vector<unsigned int> m_textures;
    std::vector<bool> m_textureSrgb;
};
