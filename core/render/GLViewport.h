#pragma once

#include <QImage>
#include <QMatrix4x4>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLWidget>
#include <QPoint>
#include <QVector3D>

#include <memory>

#include "Camera.h"
#include "GlMesh.h"
#include "Skybox.h"
#include "TextureFilter.h"
#include "viewer_core_global.h"

class Mesh;
class QDragEnterEvent;
class QDropEvent;
class QOpenGLShaderProgram;
class SceneRenderer;

namespace gltf {
class GltfScene;
} // namespace gltf

// OpenGL 视口：窗口、相机输入、Qt 事件 + 两条绘制路径。
//
//   1. OBJ 查看器路径（纹理映射实验用）：单个 Mesh + 2D 纹理 + Phong 光照 + 环境反射
//   2. glTF 场景路径（编辑器用）：SceneRenderer，PBR + 阴影 + 网格地面 + 选中框
//
// 两条路径共用同一个轨道相机与同一份环境立方体贴图。
// 职责边界：只负责"把已经准备好的资源画出来"。资源创建（网格上传、纹理生成、
// 立方体贴图烘焙）都在 setter 里完成，paintGL 里不做任何重活。
//
// 叠加层（ImGui 编辑器）通过信号接入：glInitialized() 后创建 GL 资源，
// 每帧 paintGL 末尾发出 overlayPaint() 让叠加层画在自己上面，
// glAboutToDestroy() 时先于视口释放 GL 对象。
class VIEWER_CORE_EXPORT GLViewport : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core
{
    Q_OBJECT

public:
    enum RenderMode { Surface, Wireframe };

    explicit GLViewport(QWidget* parent = nullptr);
    ~GLViewport() override;

    // ---------- OBJ 路径（插件通过 ctx->viewport 调用） ----------
    void setMesh(Mesh* mesh);           // 不接管所有权，mesh 由主窗口持有

    void setRenderMode(RenderMode mode);
    RenderMode renderMode() const { return m_renderMode; }

    void setLightingEnabled(bool on);
    bool lightingEnabled() const { return m_lighting; }
    void setLightingCoeffs(float ambient, float diffuse, float specular);

    // ---------- 纹理 ----------
    void setTextureImage(const QImage& image); // 空图等价于 clearTexture()
    void setTextureFromPath(const QString& path); // 后台线程解码，GUI 线程上传
    void clearTexture();
    bool hasTexture() const { return m_textureEnabled; }

    // 纹理过滤方式（mipmap 插件使用），默认三线性 GL_LINEAR_MIPMAP_LINEAR
    void setTextureFilter(TextureUtils::Filter filter);
    TextureUtils::Filter textureFilter() const { return m_filter; }
    // 纹理平铺次数：纹理坐标整体放大的倍数，越大越容易看出 mipmap 差异
    void setTextureTiling(float tiling);
    float textureTiling() const { return m_tiling; }
    // 给每层 mipmap 着色（调试用），直观看出 GPU 选了哪一层
    void setMipmapLevelTint(bool on);
    bool mipmapLevelTint() const { return m_mipTint; }

    // ---------- 环境映射（envmap 插件使用；场景路径把它当作 IBL 与天空盒） ----------
    // 传入等距柱状全景图（2:1），内部烘焙为立方体贴图；空图表示关闭环境映射
    void setEnvironmentMap(const QImage& panorama);
    void setEnvironmentMapFromPath(const QString& path); // 后台解码 + GPU 烘焙
    bool hasEnvironmentMap() const { return m_envEnabled; }
    void setSkyboxVisible(bool on);             // 是否把全景图画成背景天空盒
    bool skyboxVisible() const { return m_skyboxVisible; }
    void setReflectivity(float r);              // 模型表面反射环境的比例 0~1（OBJ 路径）
    float reflectivity() const { return m_reflectivity; }

    // ---------- 相机 ----------
    void resetCamera();
    // 轨道相机：绕 target 旋转，yaw/pitch 为角度，distance 为到 target 的距离（插件可设定观察视角）
    void setCameraOrbit(float yawDeg, float pitchDeg, float distance, const QVector3D& target);
    const OrbitCamera& camera() const { return m_camera; }
    OrbitCamera& camera() { return m_camera; }

    // ---------- glTF 场景路径 ----------
    void setScene(std::shared_ptr<gltf::GltfScene> scene); // 不接管所有权以外的任何事；传 nullptr 清空
    gltf::GltfScene* scene() const { return m_scene.get(); }
    SceneRenderer& sceneRenderer() { return *m_sceneRenderer; }
    // 相机对准当前内容（OBJ 或场景）的包围球
    void frameCurrentContent();

    // 叠加层用：GL 函数表与设备像素尺寸
    QOpenGLFunctions_3_3_Core* functions() { return this; }
    int framebufferWidth() const;
    int framebufferHeight() const;

signals:
    void glInitialized();
    void overlayPaint();
    void glAboutToDestroy();
    void fileDropped(const QString& path);

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void uploadMesh();
    void rebuildTexture();
    void rebuildEnvironment();
    void drawLegacyScene();
    void drawMesh(const QMatrix4x4& projView);
    void drawAxes(const QMatrix4x4& projView);
    void applySceneIfPending();

    Mesh* m_mesh = nullptr;
    bool m_meshDirty = false;

    std::unique_ptr<QOpenGLShaderProgram> m_meshProg;
    std::unique_ptr<QOpenGLShaderProgram> m_axesProg;
    GlMesh m_meshGpu;
    GlMesh m_axes;
    Skybox m_skybox;

    // 2D 纹理
    GLuint m_texture = 0;
    QImage m_pendingTexture;
    bool m_textureDirty = false;
    bool m_textureEnabled = false;
    TextureUtils::Filter m_filter = TextureUtils::Filter::LinearMipmapLinear;
    float m_tiling = 1.0f;
    bool m_mipTint = false;
    quint64 m_textureSerial = 0;   // 丢弃过期的异步解码结果

    // 环境映射
    GLuint m_envTexture = 0;
    QImage m_pendingEnv;
    bool m_envDirty = false;
    bool m_envEnabled = false;
    bool m_skyboxVisible = true;
    float m_reflectivity = 0.6f;
    quint64 m_envSerial = 0;

    RenderMode m_renderMode = Surface;
    bool m_lighting = true;
    float m_ambient = 0.2f;
    float m_diffuse = 0.8f;
    float m_specular = 0.4f;

    OrbitCamera m_camera;
    QPoint m_lastPos;

    // glTF 场景路径
    std::unique_ptr<SceneRenderer> m_sceneRenderer;
    std::shared_ptr<gltf::GltfScene> m_scene;
    bool m_sceneDirty = false;
};
