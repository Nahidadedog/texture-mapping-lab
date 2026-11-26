#pragma once

#include <QMatrix4x4>
#include <QVector3D>

#include <memory>
#include <vector>

#include "Camera.h"
#include "FrameProfiler.h"
#include "GlMesh.h"
#include "GlScene.h"
#include "ShadowMap.h"
#include "Skybox.h"
#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;
class QOpenGLShaderProgram;

namespace gltf {
class GltfScene;
struct Material;
} // namespace gltf

// 方向光参数（编辑器直接改这里的值，下一帧生效）
struct SceneLight {
    QVector3D direction{0.35f, 0.85f, 0.40f};   // 指向光源
    QVector3D color{1.0f, 0.96f, 0.90f};
    float intensity = 3.0f;
    bool castShadow = true;
    int shadowMapSize = 2048;
    float normalOffsetScale = 1.5f;    // 阴影 pass 里沿法线偏移的纹素数
    float depthBias = 0.0015f;         // 比较深度时的 NDC 偏移
};

struct SceneRenderSettings {
    float exposure = 1.0f;
    bool showGround = true;      // 场景底部的哑光地面：接收阴影贴图，让阴影有地方可落
    bool showGrid = true;
    float gridCell = 1.0f;
    bool wireframe = false;
    float envIntensity = 1.0f;
    bool showSelectionBounds = true;
};

// 每帧绘制统计（编辑器"帧耗时 / 场景信息"窗口显示）
struct SceneFrameStats {
    int drawCalls = 0;
    long long triangles = 0;
    int nodesDrawn = 0;
};

// 场景渲染器：阴影 pass -> 主 pass（不透明 -> 地面 -> 天空盒 -> 透明 -> 网格 -> 选中框）。
//
// 与 GLViewport 的分工：GLViewport 负责窗口、相机输入、Qt 事件；这里只接收相机矩阵和
// 环境贴图，把场景画到给定的 framebuffer。这样它不依赖 QWidget，可以单独测试。
//
// 每个阶段都通过 FrameProfiler 计时（CPU 作用域 + GPU 时间戳）。
class VIEWER_CORE_EXPORT SceneRenderer
{
public:
    SceneRenderer();
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    bool initialize(QOpenGLFunctions_3_3_Core* gl);
    void destroy(QOpenGLFunctions_3_3_Core* gl);

    // 设置场景并上传 GPU 资源（需要当前上下文）。传 nullptr 清空
    void setScene(QOpenGLFunctions_3_3_Core* gl, std::shared_ptr<gltf::GltfScene> scene);
    gltf::GltfScene* scene() const { return m_scene.get(); }
    bool hasRenderableScene() const { return m_scene && m_gpu.isValid(); }

    void setSelectedNode(int nodeIndex) { m_selected = nodeIndex; }
    int selectedNode() const { return m_selected; }

    SceneLight& light() { return m_light; }
    const SceneLight& light() const { return m_light; }
    SceneRenderSettings& settings() { return m_settings; }
    const SceneRenderSettings& settings() const { return m_settings; }
    FrameProfiler& profiler() { return m_profiler; }
    const SceneFrameStats& frameStats() const { return m_frameStats; }

    // 编辑器改了节点变换 / 可见性后调用：下一帧重算世界矩阵
    void notifySceneEdited();

    // 渲染一帧。width/height 为设备像素；defaultFramebuffer 是 QOpenGLWidget 的 FBO。
    // envTexture 非 0 时既用于 IBL 也可画成天空盒，skyboxVisible 只控制后者
    void render(QOpenGLFunctions_3_3_Core* gl, const OrbitCamera& camera, int width, int height,
                unsigned int envTexture, bool skyboxVisible, unsigned int defaultFramebuffer);

private:
    void renderShadowPass(QOpenGLFunctions_3_3_Core* gl);
    void renderGeometryPass(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* pbr,
                            const QMatrix4x4& viewProj, const QVector3D& eye, bool hasShadow,
                            unsigned int envTexture, bool transparentPass);
    // 场景图元和地面共用的部分：全局光照 uniform + 阴影 / 环境贴图绑定
    void setGlobalUniforms(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* pbr,
                           const QMatrix4x4& viewProj, const QVector3D& eye, bool hasShadow,
                           unsigned int envTexture);
    void unbindMaterialTextures(QOpenGLFunctions_3_3_Core* gl);
    void drawGround(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj, const QVector3D& eye,
                    bool hasShadow, unsigned int envTexture, const QVector3D& center, float extent);
    void drawPrimitives(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* program, int meshIndex,
                        bool depthPass, bool transparentPass);
    void bindMaterial(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* pbr, int materialIndex);
    void applyCullMode(QOpenGLFunctions_3_3_Core* gl, int materialIndex);
    const gltf::Material* materialAt(int index) const;
    void drawGrid(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj, const QVector3D& eye,
                  const QVector3D& center, float radius);
    void drawSelectionBounds(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj);
    float envMaxLod(QOpenGLFunctions_3_3_Core* gl, unsigned int envTexture);

    std::unique_ptr<QOpenGLShaderProgram> m_pbr;
    std::unique_ptr<QOpenGLShaderProgram> m_shadowProgram;
    std::unique_ptr<QOpenGLShaderProgram> m_gridProgram;
    std::unique_ptr<QOpenGLShaderProgram> m_flatProgram;

    GlScene m_gpu;
    ShadowMap m_shadow;
    Skybox m_skybox;
    GlMesh m_groundQuad;     // 单位四边形，模型矩阵平移 / 放大到地面尺寸
    GlMesh m_gridQuad;
    GlMesh m_boundsLines;

    std::shared_ptr<gltf::GltfScene> m_scene;
    int m_selected = -1;
    SceneLight m_light;
    SceneRenderSettings m_settings;
    FrameProfiler m_profiler;
    SceneFrameStats m_frameStats;

    unsigned int m_envLodTexture = 0;
    float m_envMaxLod = 0.0f;
};
