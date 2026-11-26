#include "SceneRenderer.h"

#include <QDebug>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QVector4D>
#include <algorithm>
#include <cmath>

#include "GlProgram.h"
#include "GltfScene.h"
#include "SceneShaders.h"

namespace {

constexpr int kUnitBaseColor = 0;
constexpr int kUnitMetallicRoughness = 1;
constexpr int kUnitNormal = 2;
constexpr int kUnitEmissive = 3;
constexpr int kUnitShadow = 4;
constexpr int kUnitEnvironment = 5;

// 没有材质的图元按"白色非金属"处理
const gltf::Material& materialOrDefault(const gltf::Material* material)
{
    static const gltf::Material kDefault;
    return material ? *material : kDefault;
}

// 深度遍历可见节点（父节点隐藏时整棵子树都不画）
template <typename Fn>
void forEachVisibleNode(gltf::GltfScene& scene, Fn&& fn)
{
    // 栈式前序遍历：根节点倒序入栈，保证出栈顺序与 glTF 里的声明顺序一致
    QVector<int> stack;
    const std::vector<int>& roots = scene.roots();
    for (auto it = roots.rbegin(); it != roots.rend(); ++it)
        stack.append(*it);
    const int meshCount = int(scene.meshes().size());
    while (!stack.isEmpty()) {
        const int index = stack.takeLast();
        const gltf::Node& node = scene.nodes()[size_t(index)];
        if (!node.visible)
            continue;
        for (int child : node.children)
            stack.append(child);
        if (node.mesh >= 0 && node.mesh < meshCount)
            fn(index, node);
    }
}

bool isBlendMaterial(const gltf::GltfScene& scene, int materialIndex)
{
    if (materialIndex < 0 || materialIndex >= int(scene.materials().size()))
        return false;
    return scene.materials()[size_t(materialIndex)].alphaMode == gltf::AlphaMode::Blend;
}

} // namespace

SceneRenderer::SceneRenderer() = default;

SceneRenderer::~SceneRenderer() = default;

bool SceneRenderer::initialize(QOpenGLFunctions_3_3_Core* gl)
{
    m_pbr = GlProgram::create(SceneShaders::kPbrVert, SceneShaders::kPbrFrag);
    m_shadowProgram = GlProgram::create(SceneShaders::kShadowVert, SceneShaders::kShadowFrag);
    m_gridProgram = GlProgram::create(SceneShaders::kGridVert, SceneShaders::kGridFrag);
    m_flatProgram = GlProgram::create(SceneShaders::kFlatVert, SceneShaders::kFlatFrag);
    if (!m_pbr || !m_shadowProgram || !m_gridProgram || !m_flatProgram)
        return false;

    // 采样器单元链接后设一次即可
    m_pbr->bind();
    m_pbr->setUniformValue("uBaseColorTex", kUnitBaseColor);
    m_pbr->setUniformValue("uMrTex", kUnitMetallicRoughness);
    m_pbr->setUniformValue("uNormalTex", kUnitNormal);
    m_pbr->setUniformValue("uEmissiveTex", kUnitEmissive);
    m_pbr->setUniformValue("uShadowMap", kUnitShadow);
    m_pbr->setUniformValue("uEnv", kUnitEnvironment);
    m_pbr->release();

    m_skybox.initialize(gl);

    // XZ 平面上的单位四边形（网格地面）
    constexpr float kQuad[] = {-1.0f, 0.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 0.0f, 1.0f};
    constexpr unsigned int kQuadIndices[] = {0, 1, 2, 0, 2, 3};
    m_gridQuad.uploadCustom(gl, kQuad, 4, {{0, 3, 3 * int(sizeof(float)), 0}}, kQuadIndices, 6);

    // 接收阴影的地面：位置 / 法线 / uv 交错，和场景图元用同一个 PBR 着色器。
    // 索引顺序保证从上方看是正面（PBR 片元里背面会翻转法线，绕反了地面就黑了）
    constexpr float kGround[] = {
        -1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f,
        1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f,
        -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f,
    };
    constexpr unsigned int kGroundIndices[] = {0, 2, 1, 0, 3, 2};
    m_groundQuad.uploadCustom(gl, kGround, 4,
                              {{0, 3, 8 * int(sizeof(float)), 0},
                               {1, 3, 8 * int(sizeof(float)), 3 * int(sizeof(float))},
                               {2, 2, 8 * int(sizeof(float)), 6 * int(sizeof(float))}},
                              kGroundIndices, 6);
    return true;
}

void SceneRenderer::destroy(QOpenGLFunctions_3_3_Core* gl)
{
    m_gpu.destroy(gl);
    m_shadow.destroy(gl);
    m_skybox.destroy();
    m_gridQuad.destroy();
    m_groundQuad.destroy();
    m_boundsLines.destroy();
    m_profiler.destroy(gl);
    m_pbr.reset();
    m_shadowProgram.reset();
    m_gridProgram.reset();
    m_flatProgram.reset();
    m_envLodTexture = 0;
}

void SceneRenderer::setScene(QOpenGLFunctions_3_3_Core* gl, std::shared_ptr<gltf::GltfScene> scene)
{
    m_scene = std::move(scene);
    m_selected = -1;
    if (m_scene)
        m_gpu.build(gl, m_scene.get());
    else
        m_gpu.destroy(gl);
}

void SceneRenderer::notifySceneEdited()
{
    if (m_scene)
        m_scene->notifyTransformsChanged();
}

void SceneRenderer::render(QOpenGLFunctions_3_3_Core* gl, const OrbitCamera& camera, int width,
                           int height, unsigned int envTexture, bool skyboxVisible,
                           unsigned int defaultFramebuffer)
{
    if (!m_pbr)
        return;
    gltf::GltfScene* scene = m_scene.get();
    if (scene)
        scene->recomputeIfDirty();

    const float aspect = height > 0 ? float(width) / float(height) : 1.0f;
    const float radius = scene ? qMax(scene->boundingRadius(), 0.01f) : 10.0f;
    const QMatrix4x4 proj = camera.projection(aspect, radius);
    const QMatrix4x4 view = camera.viewMatrix();
    const QMatrix4x4 viewProj = proj * view;
    const QVector3D eye = camera.eye();

    // ---------- 阴影 pass：把深度写进光源视角的深度纹理 ----------
    bool hasShadow = false;
    if (scene && m_gpu.isValid() && m_light.castShadow) {
        hasShadow = m_shadow.ensure(gl, m_light.shadowMapSize);
        if (hasShadow) {
            // 地面开启时把场景周围一圈也纳入阴影范围：物体投在地面上的影子
            // 沿着光的方向偏移，只按包围盒取范围会把影子截掉一截
            QVector3D shadowMin = scene->sceneMin();
            QVector3D shadowMax = scene->sceneMax();
            if (m_settings.showGround) {
                const QVector3D pad(radius, 0.0f, radius);
                shadowMin -= pad;
                shadowMax += pad;
            }
            m_shadow.fitFrustum(shadowMin, shadowMax, m_light.direction);
            m_profiler.beginGpu(gl, FrameProfiler::GpuShadowPass);
            {
                FrameProfiler::ScopedCpu scope(m_profiler, FrameProfiler::CpuShadowPass);
                renderShadowPass(gl);
            }
            m_profiler.endGpu(gl, FrameProfiler::GpuShadowPass);
        }
    }

    // ---------- 主 pass ----------
    gl->glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebuffer);
    gl->glViewport(0, 0, width, height);
    gl->glClearColor(0.15f, 0.15f, 0.17f, 1.0f);
    gl->glClearDepth(1.0);
    gl->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gl->glEnable(GL_DEPTH_TEST);
    gl->glDepthFunc(GL_LESS);
    gl->glDepthMask(GL_TRUE);
    gl->glDisable(GL_BLEND);
    gl->glDisable(GL_CULL_FACE);

    m_profiler.beginGpu(gl, FrameProfiler::GpuMainPass);
    m_frameStats = SceneFrameStats();
    // 地面 / 网格都放在场景包围盒的底面上，模型像是"摆"在地面上
    const QVector3D groundCenter = scene ? QVector3D(scene->center().x(), scene->sceneMin().y(), scene->center().z())
                                         : QVector3D(0.0f, 0.0f, 0.0f);
    // 绘制顺序：不透明 -> 地面 -> 天空盒（只填深度仍为 1 的像素）-> 透明（在天空盒之上混合）
    //            -> 网格地面 / 选中框（不写深度，最后叠加）
    if (scene && m_gpu.isValid())
        renderGeometryPass(gl, m_pbr.get(), viewProj, eye, hasShadow, envTexture, false);

    // 相机钻到地面以下时不画地面，免得整块挡住模型
    if (m_settings.showGround && eye.y() > groundCenter.y()) {
        FrameProfiler::ScopedCpu scope(m_profiler, FrameProfiler::CpuGroundPass);
        drawGround(gl, viewProj, eye, hasShadow, envTexture, groundCenter, qMax(radius * 8.0f, 50.0f));
    }

    // 天空盒只是"背景"：关掉它不影响 IBL（envTexture 照常参与 PBR 光照）
    if (envTexture && skyboxVisible) {
        FrameProfiler::ScopedCpu scope(m_profiler, FrameProfiler::CpuSkyboxPass);
        m_skybox.draw(gl, proj, view, envTexture);
    }

    if (scene && m_gpu.isValid())
        renderGeometryPass(gl, m_pbr.get(), viewProj, eye, hasShadow, envTexture, true);

    if (m_settings.showGrid) {
        // 网格地面：半透明，写颜色不写深度，放在所有实体之后
        gl->glDepthMask(GL_FALSE);
        gl->glEnable(GL_BLEND);
        gl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        // 和地面共面时抬起来一点点，避免深度值抖动导致网格线时隐时现
        QVector3D gridCenter = groundCenter;
        if (m_settings.showGround && eye.y() > groundCenter.y())
            gridCenter.setY(groundCenter.y() + radius * 0.001f);
        drawGrid(gl, viewProj, eye, gridCenter, radius);
        gl->glDisable(GL_BLEND);
        gl->glDepthMask(GL_TRUE);
    }

    if (m_settings.showSelectionBounds && m_selected >= 0 && scene)
        drawSelectionBounds(gl, viewProj);

    m_profiler.endGpu(gl, FrameProfiler::GpuMainPass);

    // 还原状态：QOpenGLWidget 的 FBO 与 ImGui 叠加层都假设默认状态
    gl->glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebuffer);
    gl->glViewport(0, 0, width, height);
    gl->glDepthFunc(GL_LESS);
    gl->glDisable(GL_BLEND);
    gl->glCullFace(GL_BACK);
    gl->glDisable(GL_CULL_FACE);
    gl->glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

void SceneRenderer::renderShadowPass(QOpenGLFunctions_3_3_Core* gl)
{
    if (!m_shadow.begin(gl))
        return;
    gl->glEnable(GL_DEPTH_TEST);
    gl->glDepthFunc(GL_LESS);
    gl->glDepthMask(GL_TRUE);
    gl->glDisable(GL_BLEND);
    // 只画背面：深度值更靠后，配合法线偏移能大幅减少 acne
    gl->glEnable(GL_CULL_FACE);
    gl->glCullFace(GL_FRONT);

    m_shadowProgram->bind();
    m_shadowProgram->setUniformValue("uLightViewProj", m_shadow.viewProj());
    m_shadowProgram->setUniformValue("uNormalOffset",
                                     m_shadow.texelWorldSize() * m_light.normalOffsetScale);
    forEachVisibleNode(*m_scene, [&](int index, const gltf::Node& node) {
        m_shadowProgram->setUniformValue("uModel", m_scene->worldMatrix(index));
        drawPrimitives(gl, m_shadowProgram.get(), node.mesh, true, false);
    });
    m_shadowProgram->release();
    gl->glCullFace(GL_BACK);
}

void SceneRenderer::renderGeometryPass(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* pbr,
                                        const QMatrix4x4& viewProj, const QVector3D& eye, bool hasShadow,
                                        unsigned int envTexture, bool transparentPass)
{
    FrameProfiler::ScopedCpu scope(m_profiler,
                                   transparentPass ? FrameProfiler::CpuTransparentPass
                                                   : FrameProfiler::CpuOpaquePass);

    // 先挑出本 pass 要画的节点；透明物体按"节点原点到相机的距离"从远到近排序
    struct Item {
        int node;
        float distanceSq;
    };
    QVector<Item> items;
    forEachVisibleNode(*m_scene, [&](int index, const gltf::Node& node) {
        bool anyOpaque = false;
        bool anyBlend = false;
        for (const auto& primPtr : m_gpu.meshes()[size_t(node.mesh)].primitives) {
            const GlScene::GpuPrimitive& prim = *primPtr;
            if (isBlendMaterial(*m_scene, prim.material))
                anyBlend = true;
            else
                anyOpaque = true;
        }
        if (transparentPass ? anyBlend : anyOpaque) {
            const QVector3D origin = m_scene->worldMatrix(index).map(QVector3D(0.0f, 0.0f, 0.0f));
            items.append(Item{index, (origin - eye).lengthSquared()});
        }
    });
    if (items.isEmpty())
        return;
    if (transparentPass) {
        std::sort(items.begin(), items.end(),
                  [](const Item& a, const Item& b) { return a.distanceSq > b.distanceSq; });
    }

    pbr->bind();
    // 全局 uniform + 阴影 / 环境贴图绑定：与地面共用同一套
    setGlobalUniforms(gl, pbr, viewProj, eye, hasShadow, envTexture);
    if (m_settings.wireframe)
        gl->glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    if (transparentPass) {
        gl->glEnable(GL_BLEND);
        gl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl->glDepthMask(GL_FALSE);   // 透明物体不写深度，后画的才能混上来
    }

    for (const Item& item : items) {
        const QMatrix4x4& world = m_scene->worldMatrix(item.node);
        pbr->setUniformValue("uModel", world);
        pbr->setUniformValue("uNormalMatrix", world.normalMatrix());
        drawPrimitives(gl, pbr, m_scene->nodes()[size_t(item.node)].mesh, false, transparentPass);
    }

    if (transparentPass) {
        gl->glDepthMask(GL_TRUE);
        gl->glDisable(GL_BLEND);
    }
    if (m_settings.wireframe)
        gl->glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    // applyCullMode 按材质开关过背面剔除，这里恢复成主 pass 的约定（不剔除）
    gl->glDisable(GL_CULL_FACE);

    unbindMaterialTextures(gl);
    pbr->release();
}

void SceneRenderer::setGlobalUniforms(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* pbr,
                                      const QMatrix4x4& viewProj, const QVector3D& eye, bool hasShadow,
                                      unsigned int envTexture)
{
    QVector3D lightDir = m_light.direction;
    if (lightDir.lengthSquared() < 1e-8f)
        lightDir = QVector3D(0.0f, 1.0f, 0.0f);
    lightDir.normalize();
    pbr->setUniformValue("uViewProj", viewProj);
    pbr->setUniformValue("uEye", eye);
    pbr->setUniformValue("uLightDir", lightDir);
    pbr->setUniformValue("uLightRadiance", m_light.color * m_light.intensity);
    pbr->setUniformValue("uHasShadow", hasShadow);
    pbr->setUniformValue("uShadowBias", m_light.depthBias);
    pbr->setUniformValue("uHasEnv", envTexture != 0);
    pbr->setUniformValue("uEnvMaxLod", envMaxLod(gl, envTexture));
    pbr->setUniformValue("uEnvIntensity", m_settings.envIntensity);
    pbr->setUniformValue("uAmbientSky", QVector3D(0.45f, 0.55f, 0.75f));
    pbr->setUniformValue("uAmbientGround", QVector3D(0.20f, 0.18f, 0.16f));
    pbr->setUniformValue("uExposure", m_settings.exposure);
    pbr->setUniformValue("uLightViewProj", m_shadow.viewProj());

    gl->glActiveTexture(GL_TEXTURE0 + kUnitShadow);
    gl->glBindTexture(GL_TEXTURE_2D, hasShadow ? m_shadow.texture() : 0);
    gl->glActiveTexture(GL_TEXTURE0 + kUnitEnvironment);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, envTexture);
}

void SceneRenderer::unbindMaterialTextures(QOpenGLFunctions_3_3_Core* gl)
{
    for (int unit : {kUnitBaseColor, kUnitMetallicRoughness, kUnitNormal, kUnitEmissive, kUnitShadow}) {
        gl->glActiveTexture(GL_TEXTURE0 + unit);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
    }
    gl->glActiveTexture(GL_TEXTURE0 + kUnitEnvironment);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    gl->glActiveTexture(GL_TEXTURE0);
}

void SceneRenderer::drawGround(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj,
                               const QVector3D& eye, bool hasShadow, unsigned int envTexture,
                               const QVector3D& center, float extent)
{
    QOpenGLShaderProgram* pbr = m_pbr.get();
    pbr->bind();
    setGlobalUniforms(gl, pbr, viewProj, eye, hasShadow, envTexture);

    // 哑光深灰：金属度 0、粗糙度接近 1。反照率压低到 0.1 左右，
    // 在 3.0 强度的主光 + 半球环境光下大约呈现 0x60 的中性灰，不会喧宾夺主
    pbr->setUniformValue("uHasBaseColorTex", false);
    pbr->setUniformValue("uHasMrTex", false);
    pbr->setUniformValue("uHasNormalTex", false);
    pbr->setUniformValue("uHasEmissiveTex", false);
    pbr->setUniformValue("uBaseColorFactor", QVector4D(0.11f, 0.115f, 0.125f, 1.0f));
    pbr->setUniformValue("uMetallic", 0.0f);
    pbr->setUniformValue("uRoughness", 0.95f);
    pbr->setUniformValue("uAlphaMode", 0);
    // 材质 uniform 是"粘"的：不设就会沿用上一个网格材质的值（自发光默认是纯白）
    pbr->setUniformValue("uEmissiveFactor", QVector3D(0.0f, 0.0f, 0.0f));

    QMatrix4x4 model;
    model.translate(center);
    model.scale(extent, 1.0f, extent);
    pbr->setUniformValue("uModel", model);
    pbr->setUniformValue("uNormalMatrix", model.normalMatrix());

    gl->glDisable(GL_CULL_FACE);
    m_groundQuad.bind();
    m_groundQuad.draw(gl, GL_TRIANGLES);
    m_groundQuad.release(gl);
    ++m_frameStats.drawCalls;
    m_frameStats.triangles += 2;

    unbindMaterialTextures(gl);
    pbr->release();
}

const gltf::Material* SceneRenderer::materialAt(int index) const
{
    if (!m_scene || index < 0 || index >= int(m_scene->materials().size()))
        return nullptr;
    return &m_scene->materials()[size_t(index)];
}

void SceneRenderer::drawPrimitives(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* program,
                                   int meshIndex, bool depthPass, bool transparentPass)
{
    bool drawn = false;
    for (const auto& primPtr : m_gpu.meshes()[size_t(meshIndex)].primitives) {
        GlScene::GpuPrimitive& prim = *primPtr;
        if (depthPass) {
            // 深度 pass 不做 alpha 测试：MASK 材质镂空处的影子会被近似为实心
        } else if (isBlendMaterial(*m_scene, prim.material) != transparentPass) {
            continue;   // 不透明 pass 只画非 BLEND 图元，透明 pass 只画 BLEND 图元
        } else {
            bindMaterial(gl, program, prim.material);
            applyCullMode(gl, prim.material);
            ++m_frameStats.drawCalls;
            m_frameStats.triangles += prim.triangleCount;
        }
        prim.mesh.bind();
        prim.mesh.draw(gl, GL_TRIANGLES);
        prim.mesh.release(gl);
        drawn = true;
    }
    if (drawn && !depthPass)
        ++m_frameStats.nodesDrawn;
}

void SceneRenderer::applyCullMode(QOpenGLFunctions_3_3_Core* gl, int materialIndex)
{
    const gltf::Material* material = materialAt(materialIndex);
    if (material && material->doubleSided)
        gl->glDisable(GL_CULL_FACE);
    else
        gl->glEnable(GL_CULL_FACE);
    gl->glCullFace(GL_BACK);
}

void SceneRenderer::bindMaterial(QOpenGLFunctions_3_3_Core* gl, QOpenGLShaderProgram* pbr,
                                 int materialIndex)
{
    const gltf::Material& mat = materialOrDefault(materialAt(materialIndex));

    const unsigned int baseTex = m_gpu.texture(mat.baseColorTexture);
    const unsigned int mrTex = m_gpu.texture(mat.metallicRoughnessTexture);
    const unsigned int normalTex = m_gpu.texture(mat.normalTexture);
    const unsigned int emissiveTex = m_gpu.texture(mat.emissiveTexture);

    pbr->setUniformValue("uHasBaseColorTex", baseTex != 0);
    pbr->setUniformValue("uBaseColorTexIsLinear",
                         baseTex != 0 && !m_gpu.textureIsSrgb(mat.baseColorTexture));
    pbr->setUniformValue("uHasMrTex", mrTex != 0);
    pbr->setUniformValue("uHasNormalTex", normalTex != 0);
    pbr->setUniformValue("uHasEmissiveTex", emissiveTex != 0);

    pbr->setUniformValue("uBaseColorFactor",
                         QVector4D(mat.baseColorFactor[0], mat.baseColorFactor[1],
                                   mat.baseColorFactor[2], mat.baseColorFactor[3]));
    pbr->setUniformValue("uMetallic", mat.metallicFactor);
    pbr->setUniformValue("uRoughness", mat.roughnessFactor);
    pbr->setUniformValue("uNormalScale", mat.normalScale);
    pbr->setUniformValue("uEmissiveFactor",
                         QVector3D(mat.emissiveFactor[0], mat.emissiveFactor[1], mat.emissiveFactor[2]));
    pbr->setUniformValue("uAlphaMode", int(mat.alphaMode == gltf::AlphaMode::Mask ? 1
                                              : mat.alphaMode == gltf::AlphaMode::Blend ? 2 : 0));
    pbr->setUniformValue("uAlphaCutoff", mat.alphaCutoff);

    gl->glActiveTexture(GL_TEXTURE0 + kUnitBaseColor);
    gl->glBindTexture(GL_TEXTURE_2D, baseTex);
    gl->glActiveTexture(GL_TEXTURE0 + kUnitMetallicRoughness);
    gl->glBindTexture(GL_TEXTURE_2D, mrTex);
    gl->glActiveTexture(GL_TEXTURE0 + kUnitNormal);
    gl->glBindTexture(GL_TEXTURE_2D, normalTex);
    gl->glActiveTexture(GL_TEXTURE0 + kUnitEmissive);
    gl->glBindTexture(GL_TEXTURE_2D, emissiveTex);
    gl->glActiveTexture(GL_TEXTURE0);
}

void SceneRenderer::drawGrid(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj,
                             const QVector3D& eye, const QVector3D& center, float radius)
{
    const float extent = qMax(radius * 8.0f, 50.0f);
    // 几何 pass 按材质开过背面剔除，四边形从上方看是反面，这里必须关掉
    gl->glDisable(GL_CULL_FACE);
    m_gridProgram->bind();
    m_gridProgram->setUniformValue("uViewProj", viewProj);
    m_gridProgram->setUniformValue("uCenter", center);
    m_gridProgram->setUniformValue("uExtent", extent);
    m_gridProgram->setUniformValue("uEye", eye);
    m_gridProgram->setUniformValue("uCell", qMax(0.01f, m_settings.gridCell));
    m_gridProgram->setUniformValue("uColor", QVector3D(0.75f, 0.78f, 0.85f));
    m_gridProgram->setUniformValue("uFadeRadius", extent * 0.75f);
    m_gridQuad.bind();
    m_gridQuad.draw(gl, GL_TRIANGLES);
    m_gridQuad.release(gl);
    m_gridProgram->release();
}

void SceneRenderer::drawSelectionBounds(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj)
{
    QVector3D min;
    QVector3D max;
    m_scene->subtreeBounds(m_selected, &min, &max);
    if (min.x() > max.x())
        return;

    // 12 条棱，每条 2 个顶点
    const QVector3D c[8] = {
        {min.x(), min.y(), min.z()}, {max.x(), min.y(), min.z()}, {max.x(), max.y(), min.z()}, {min.x(), max.y(), min.z()},
        {min.x(), min.y(), max.z()}, {max.x(), min.y(), max.z()}, {max.x(), max.y(), max.z()}, {min.x(), max.y(), max.z()},
    };
    constexpr int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    float lines[24 * 3];
    for (int e = 0; e < 12; ++e) {
        for (int k = 0; k < 2; ++k) {
            const QVector3D& p = c[edges[e][k]];
            lines[(e * 2 + k) * 3 + 0] = p.x();
            lines[(e * 2 + k) * 3 + 1] = p.y();
            lines[(e * 2 + k) * 3 + 2] = p.z();
        }
    }
    m_boundsLines.uploadCustom(gl, lines, 24, {{0, 3, 3 * int(sizeof(float)), 0}});

    m_flatProgram->bind();
    m_flatProgram->setUniformValue("uMvp", viewProj);
    m_flatProgram->setUniformValue("uColor", QVector4D(1.0f, 0.62f, 0.15f, 1.0f));
    m_boundsLines.bind();
    m_boundsLines.draw(gl, GL_LINES);
    m_boundsLines.release(gl);
    m_flatProgram->release();
}

float SceneRenderer::envMaxLod(QOpenGLFunctions_3_3_Core* gl, unsigned int envTexture)
{
    if (envTexture == m_envLodTexture)
        return m_envMaxLod;
    m_envLodTexture = envTexture;
    m_envMaxLod = 0.0f;
    if (!envTexture)
        return 0.0f;
    // 逐级查询宽度，直到没有 mip 为止（GL 3.3 没有 glGetTextureLevelParameteriv）
    gl->glActiveTexture(GL_TEXTURE0 + kUnitEnvironment);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, envTexture);
    int level = 0;
    while (level < 16) {
        GLint w = 0;
        gl->glGetTexLevelParameteriv(GL_TEXTURE_CUBE_MAP_POSITIVE_X, level, GL_TEXTURE_WIDTH, &w);
        if (w <= 0)
            break;
        ++level;
    }
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    m_envMaxLod = float(qMax(0, level - 1));
    return m_envMaxLod;
}
