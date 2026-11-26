#include "GLViewport.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QImageReader>
#include <QMouseEvent>
#include <QMimeData>
#include <QOpenGLShaderProgram>
#include <QUrl>
#include <QWheelEvent>
#include <QtMath>

#include <memory>

#include "CubeMapBaker.h"
#include "GlProgram.h"
#include "Mesh.h"
#include "SceneRenderer.h"
#include "TextureUtils.h"
#include "GltfScene.h"
#include "Async.h"

namespace {

// ---------------- 模型着色器（OBJ 路径） ----------------
// uTiling：纹理坐标缩放倍数（>1 时纹理重复平铺，便于观察 mipmap 的缩小过滤效果）
// 纹理坐标的 v 在这里翻转（QImage 原点在左上角，GL 纹理 t=0 在底部），
// 这样就不必像旧实现那样在上传前 mirrored() 整图拷贝一次。
const char* kMeshVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
uniform mat4 uMvp;
uniform float uTiling;
out vec3 vNormal;
out vec3 vWorldPos;
out vec2 vUv;
void main()
{
    vNormal = aNormal;
    vWorldPos = aPos;
    vUv = vec2(aUv.x * uTiling, 1.0 - aUv.y * uTiling);
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)GLSL";

// Phong 光照 + 可选 2D 纹理 + 可选环境映射（立方体贴图反射）
const char* kMeshFrag = R"GLSL(
#version 330 core
in vec3 vNormal;
in vec3 vWorldPos;
in vec2 vUv;
uniform vec3 uLightPos;
uniform vec3 uEyePos;
uniform vec3 uBaseColor;
uniform float uAmbient;
uniform float uDiffuse;
uniform float uSpecular;
uniform bool uLighting;
uniform bool uUseTexture;
uniform sampler2D uTex;
uniform bool uUseEnv;
uniform float uReflectivity;
uniform samplerCube uEnv;
out vec4 fragColor;
void main()
{
    vec3 base = uUseTexture ? texture(uTex, vUv).rgb : uBaseColor;
    vec3 n = normalize(vNormal);
    if (!gl_FrontFacing) n = -n;

    vec3 color = base;
    if (uLighting) {
        vec3 l = normalize(uLightPos - vWorldPos);
        vec3 v = normalize(uEyePos - vWorldPos);
        vec3 r = reflect(-l, n);
        float diff = max(dot(n, l), 0.0);
        float spec = pow(max(dot(r, v), 0.0), 32.0);
        color = uAmbient * base + uDiffuse * diff * base + uSpecular * spec * vec3(1.0);
    }

    if (uUseEnv) {
        // 环境映射：视线 I 关于法线 N 的反射方向 R 作为立方体贴图的采样方向
        vec3 I = normalize(vWorldPos - uEyePos);
        vec3 R = reflect(I, n);
        color = mix(color, texture(uEnv, R).rgb, uReflectivity);
    }
    fragColor = vec4(color, 1.0);
}
)GLSL";

const char* kAxesVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aColor;
uniform mat4 uMvp;
out vec3 vColor;
void main()
{
    vColor = aColor;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)GLSL";

const char* kAxesFrag = R"GLSL(
#version 330 core
in vec3 vColor;
out vec4 fragColor;
void main() { fragColor = vec4(vColor, 1.0); }
)GLSL";

// 单位坐标轴线段：位置(3) + 颜色(3)
constexpr float kAxes[] = {
    0, 0, 0,  1, 0, 0,   1, 0, 0,  1, 0, 0, // X 红
    0, 0, 0,  0, 1, 0,   0, 1, 0,  0, 1, 0, // Y 绿
    0, 0, 0,  0, 0, 1,   0, 0, 1,  0, 0, 1, // Z 蓝
};

bool isSupportedModelFile(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("obj") || suffix == QLatin1String("gltf") || suffix == QLatin1String("glb");
}

} // namespace

GLViewport::GLViewport(QWidget* parent) : QOpenGLWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    m_sceneRenderer = std::make_unique<SceneRenderer>();
}

GLViewport::~GLViewport()
{
    makeCurrent();
    // 叠加层（ImGui）必须赶在视口释放 GL 对象之前拆掉自己的字体纹理 / 着色器
    emit glAboutToDestroy();
    if (m_texture)
        glDeleteTextures(1, &m_texture);
    if (m_envTexture)
        glDeleteTextures(1, &m_envTexture);
    // 必须在上下文还 current 时释放，成员析构时上下文已经没了
    m_sceneRenderer->destroy(this);
    m_meshGpu.destroy();
    m_axes.destroy();
    m_skybox.destroy();
    m_meshProg.reset();
    m_axesProg.reset();
    doneCurrent();
}

void GLViewport::setMesh(Mesh* mesh)
{
    m_mesh = mesh;
    if (isValid()) {
        makeCurrent();
        uploadMesh();
        doneCurrent();
    } else {
        m_meshDirty = true;
    }
    resetCamera();
}

void GLViewport::setRenderMode(RenderMode mode)
{
    m_renderMode = mode;
    update();
}

void GLViewport::setLightingEnabled(bool on)
{
    m_lighting = on;
    update();
}

void GLViewport::setLightingCoeffs(float ambient, float diffuse, float specular)
{
    m_ambient = ambient;
    m_diffuse = diffuse;
    m_specular = specular;
    update();
}

void GLViewport::setTextureImage(const QImage& image)
{
    m_pendingTexture = image;
    m_textureEnabled = !image.isNull();
    if (isValid()) {
        makeCurrent();
        rebuildTexture();
        doneCurrent();
    } else {
        m_textureDirty = true;
    }
    update();
}

void GLViewport::setTextureFromPath(const QString& path)
{
    const quint64 serial = ++m_textureSerial;
    auto image = std::make_shared<QImage>();
    async_util::run(this,
        [path, image] { *image = QImage(path); },
        [this, image, serial] {
            if (serial != m_textureSerial)
                return; // 已被更新的选择取代
            setTextureImage(*image);
        });
}

void GLViewport::clearTexture()
{
    setTextureImage(QImage());
}

void GLViewport::setTextureFilter(TextureUtils::Filter filter)
{
    m_filter = filter;
    // 只改纹理参数，不必重新上传图像
    if (m_texture && isValid()) {
        makeCurrent();
        glBindTexture(GL_TEXTURE_2D, m_texture);
        TextureUtils::applyFilter(this, GL_TEXTURE_2D, m_filter);
        glBindTexture(GL_TEXTURE_2D, 0);
        doneCurrent();
    }
    update();
}

void GLViewport::setTextureTiling(float tiling)
{
    m_tiling = tiling;
    update();
}

void GLViewport::setMipmapLevelTint(bool on)
{
    if (m_mipTint == on)
        return;
    m_mipTint = on;
    // 着色版与原版 mipmap 链内容不同，需要重新生成纹理
    if (m_textureEnabled)
        setTextureImage(m_pendingTexture);
    update();
}

void GLViewport::setEnvironmentMap(const QImage& panorama)
{
    m_pendingEnv = panorama;
    m_envEnabled = !panorama.isNull();
    if (isValid()) {
        makeCurrent();
        rebuildEnvironment();
        doneCurrent();
    } else {
        m_envDirty = true;
    }
    update();
}

void GLViewport::setEnvironmentMapFromPath(const QString& path)
{
    const quint64 serial = ++m_envSerial;
    auto image = std::make_shared<QImage>();
    async_util::run(this,
        [path, image] {
            // 全景图只用于烘焙 1024² 的立方体贴图，先按 4096 宽解码足够，避免 8K 图占满内存
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QSize size = reader.size();
            if (size.isValid() && size.width() > 4096)
                reader.setScaledSize(QSize(4096, qMax(1, size.height() * 4096 / size.width())));
            *image = reader.read();
        },
        [this, image, serial] {
            if (serial != m_envSerial)
                return;
            setEnvironmentMap(*image);
        });
}

void GLViewport::setSkyboxVisible(bool on)
{
    m_skyboxVisible = on;
    update();
}

void GLViewport::setReflectivity(float r)
{
    m_reflectivity = qBound(0.0f, r, 1.0f);
    update();
}

void GLViewport::resetCamera()
{
    if (m_mesh) {
        m_camera.target = m_mesh->center();
        m_camera.distance = m_mesh->boundingRadius() * 3.0f;
    } else if (m_scene) {
        m_camera.frame(m_scene->center(), m_scene->boundingRadius(),
                       height() > 0 ? float(width()) / float(height()) : 1.0f);
    } else {
        m_camera.target = QVector3D(0, 0, 0);
        m_camera.distance = 60.0f;
    }
    update();
}

void GLViewport::setCameraOrbit(float yawDeg, float pitchDeg, float distance, const QVector3D& target)
{
    m_camera.setOrbit(yawDeg, pitchDeg, distance, target);
    update();
}

void GLViewport::frameCurrentContent()
{
    resetCamera();
}

int GLViewport::framebufferWidth() const
{
    return qRound(width() * devicePixelRatioF());
}

int GLViewport::framebufferHeight() const
{
    return qRound(height() * devicePixelRatioF());
}

// ---------- glTF 场景路径 ----------

void GLViewport::setScene(std::shared_ptr<gltf::GltfScene> scene)
{
    m_scene = std::move(scene);
    applySceneIfPending();
    if (m_scene) {
        // 新场景：固定一个 3/4 视角，再按包围球取景
        m_camera.yawDeg = 35.0f;
        m_camera.pitchDeg = 20.0f;
        m_camera.frame(m_scene->center(), m_scene->boundingRadius(),
                       height() > 0 ? float(width()) / float(height()) : 1.0f);
    }
    update();
}

void GLViewport::applySceneIfPending()
{
    if (isValid()) {
        makeCurrent();
        m_sceneRenderer->setScene(this, m_scene);
        doneCurrent();
    } else {
        m_sceneDirty = true;
    }
}

void GLViewport::initializeGL()
{
    initializeOpenGLFunctions();
    glClearColor(0.15f, 0.15f, 0.17f, 1.0f);
    glEnable(GL_DEPTH_TEST);

    m_meshProg = GlProgram::create(kMeshVert, kMeshFrag);
    m_axesProg = GlProgram::create(kAxesVert, kAxesFrag);

    // 采样器单元链接后设一次即可，不必每帧重复
    if (m_meshProg) {
        m_meshProg->bind();
        m_meshProg->setUniformValue("uTex", 0);
        m_meshProg->setUniformValue("uEnv", 1);
        m_meshProg->release();
    }

    constexpr int axesStride = 6 * int(sizeof(float));
    m_axes.uploadCustom(this, kAxes, 6,
                        {{0, 3, axesStride, 0}, {1, 3, axesStride, 3 * int(sizeof(float))}});

    m_skybox.initialize(this);
    m_sceneRenderer->initialize(this);

    // 把 setter 在 initializeGL 之前攒下的资源补建出来
    if (m_meshDirty)
        uploadMesh();
    if (m_textureDirty)
        rebuildTexture();
    if (m_envDirty)
        rebuildEnvironment();
    if (m_sceneDirty) {
        m_sceneDirty = false;
        m_sceneRenderer->setScene(this, m_scene);
    }

    // 叠加层（ImGui 编辑器）从这一刻起可以创建自己的 GL 资源
    emit glInitialized();
}

void GLViewport::resizeGL(int, int)
{
    // QOpenGLWidget 在每次 paintGL 前会按设备像素自动设置视口，这里无需处理
}

void GLViewport::paintGL()
{
    FrameProfiler& profiler = m_sceneRenderer->profiler();
    profiler.beginFrame(this);

    if (m_scene) {
        m_sceneRenderer->render(this, m_camera, framebufferWidth(), framebufferHeight(),
                                m_envEnabled ? m_envTexture : 0, m_skyboxVisible,
                                defaultFramebufferObject());
    } else {
        drawLegacyScene();
    }

    {
        FrameProfiler::ScopedCpu scope(profiler, FrameProfiler::CpuOverlay);
        emit overlayPaint();   // ImGui 等叠加层在这里画
    }
    profiler.endFrame();
}

void GLViewport::drawLegacyScene()
{
    const unsigned int defaultFbo = defaultFramebufferObject();
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFbo);
    glViewport(0, 0, framebufferWidth(), framebufferHeight());
    glClearColor(0.15f, 0.15f, 0.17f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const bool hasMesh = m_mesh && m_meshGpu.isValid() && m_meshProg;
    const bool drawSky = m_envEnabled && m_envTexture && m_skyboxVisible;
    if (!hasMesh && !drawSky)
        return;

    const float radius = hasMesh ? m_mesh->boundingRadius() : 1.0f;
    const float viewWidth = float(width());
    const float viewHeight = float(height());
    const float aspect = viewHeight > 0.0f ? viewWidth / viewHeight : 1.0f;
    const QMatrix4x4 proj = m_camera.projection(aspect, radius);
    const QMatrix4x4 view = m_camera.viewMatrix();
    const QMatrix4x4 projView = proj * view;

    if (hasMesh) {
        drawMesh(projView);
        drawAxes(projView);
    }
    // 天空盒最后画：深度恒为 1，只填充模型没有覆盖的像素，节省片元计算
    if (drawSky)
        m_skybox.draw(this, proj, view, m_envTexture);
}

void GLViewport::uploadMesh()
{
    m_meshDirty = false;
    if (!m_mesh) {
        m_meshGpu.destroy();
        return;
    }
    m_meshGpu.upload(this,
                     m_mesh->positions().data(),
                     m_mesh->normals().data(),
                     m_mesh->texCoords().data(),
                     m_mesh->indices().data(),
                     int(m_mesh->indices().size()),
                     m_mesh->vertexCount());
}

void GLViewport::rebuildTexture()
{
    m_textureDirty = false;
    if (m_texture) {
        glDeleteTextures(1, &m_texture);
        m_texture = 0;
    }
    if (!m_textureEnabled || m_pendingTexture.isNull())
        return;
    // 默认交给 GPU 生成 mipmap；只有"按层着色"调试模式才走 CPU 链
    m_texture = TextureUtils::createTexture2D(this, m_pendingTexture, m_mipTint);
    if (m_texture) {
        glBindTexture(GL_TEXTURE_2D, m_texture);
        TextureUtils::applyFilter(this, GL_TEXTURE_2D, m_filter);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}

void GLViewport::rebuildEnvironment()
{
    m_envDirty = false;
    if (m_envTexture) {
        glDeleteTextures(1, &m_envTexture);
        m_envTexture = 0;
    }
    if (!m_envEnabled || m_pendingEnv.isNull())
        return;
    // GPU 烘焙：约几毫秒；失败（FBO 不可用等）时退回逐像素 CPU 重采样
    m_envTexture = CubeMapBaker::bake(this, m_pendingEnv, 1024);
    if (!m_envTexture)
        m_envTexture = TextureUtils::createCubeMapFromPanorama(this, m_pendingEnv, 1024);
    m_pendingEnv = QImage(); // 已上传到显存，释放内存中的大图
}

void GLViewport::drawMesh(const QMatrix4x4& projView)
{
    if (m_renderMode == Wireframe)
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

    const bool useTex = m_textureEnabled && m_texture;
    const bool useEnv = m_envEnabled && m_envTexture;

    m_meshProg->bind();
    m_meshProg->setUniformValue("uMvp", projView);
    const QVector3D eye = m_camera.eye();
    m_meshProg->setUniformValue("uLightPos", eye);
    m_meshProg->setUniformValue("uEyePos", eye);
    m_meshProg->setUniformValue("uBaseColor", QVector3D(1.0f, 1.0f, 1.0f));
    m_meshProg->setUniformValue("uAmbient", m_ambient);
    m_meshProg->setUniformValue("uDiffuse", m_diffuse);
    m_meshProg->setUniformValue("uSpecular", m_specular);
    m_meshProg->setUniformValue("uLighting", m_lighting);
    m_meshProg->setUniformValue("uTiling", m_tiling);
    m_meshProg->setUniformValue("uUseTexture", useTex);
    m_meshProg->setUniformValue("uUseEnv", useEnv);
    m_meshProg->setUniformValue("uReflectivity", m_reflectivity);

    // 纹理单元 0：2D 纹理；纹理单元 1：环境立方体贴图
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, useTex ? m_texture : 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_CUBE_MAP, useEnv ? m_envTexture : 0);

    m_meshGpu.bind();
    m_meshGpu.draw(this, GL_TRIANGLES);
    m_meshGpu.release(this);

    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_meshProg->release();

    if (m_renderMode == Wireframe)
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

void GLViewport::drawAxes(const QMatrix4x4& projView)
{
    if (!m_axesProg)
        return;
    QMatrix4x4 model;
    model.translate(m_mesh->center());
    model.scale(m_mesh->boundingRadius());

    m_axesProg->bind();
    m_axesProg->setUniformValue("uMvp", projView * model);
    m_axes.bind();
    m_axes.draw(this, GL_LINES);
    m_axes.release(this);
    m_axesProg->release();
}

void GLViewport::mousePressEvent(QMouseEvent* event)
{
    m_lastPos = event->pos();
    QOpenGLWidget::mousePressEvent(event);
}

void GLViewport::mouseMoveEvent(QMouseEvent* event)
{
    const QPoint delta = event->pos() - m_lastPos;
    m_lastPos = event->pos();

    if (event->buttons() & Qt::LeftButton) {
        m_camera.orbit(float(delta.x()), float(delta.y()));
        update();
    } else if (event->buttons() & (Qt::RightButton | Qt::MiddleButton)) {
        m_camera.pan(float(delta.x()), float(delta.y()));
        update();
    }
    QOpenGLWidget::mouseMoveEvent(event);
}

void GLViewport::wheelEvent(QWheelEvent* event)
{
    const float steps = event->angleDelta().y() / 120.0f;
    m_camera.zoom(steps);
    update();
    event->accept();
}

void GLViewport::dragEnterEvent(QDragEnterEvent* event)
{
    if (!event->mimeData()->hasUrls())
        return;
    for (const QUrl& url : event->mimeData()->urls()) {
        const QString path = url.toLocalFile();
        if (!path.isEmpty() && isSupportedModelFile(path)) {
            event->acceptProposedAction();
            return;
        }
    }
}

void GLViewport::dropEvent(QDropEvent* event)
{
    for (const QUrl& url : event->mimeData()->urls()) {
        const QString path = url.toLocalFile();
        if (!path.isEmpty() && isSupportedModelFile(path)) {
            emit fileDropped(path);
            event->acceptProposedAction();
            return;
        }
    }
}
