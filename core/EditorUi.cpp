#include "EditorUi.h"

#include <algorithm>
#include <cstring>

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMainWindow>
#include <QTimer>

#include "imgui.h"

#include "GLViewport.h"
#include "Scene.h"
#include "SceneRenderer.h"
#include "TextureUtils.h"
#include "ViewerContext.h"

namespace {

const char* kDebugViewNames[] = {
    "着色结果", "基础色", "世界法线", "粗糙度", "金属度", "环境光遮蔽", "阴影因子",
};

QString bytesText(int triangles)
{
    return QStringLiteral("%1").arg(triangles);
}

} // namespace

void EditorUi::placeWindow(float x, float y, float width, float height)
{
    if (!m_applyLayout)
        return;
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
}

void EditorUi::draw(GLViewport* viewport, ViewerContext* context)
{
    Scene* scene = viewport->scene();
    SceneRenderer* renderer = viewport->sceneRenderer();

    if (scene != m_lastScene) {
        m_lastScene = scene;
        if (!scene || m_selectedNode >= static_cast<int>(scene->nodes.size()))
            m_selectedNode = -1;
        m_lastInspected = -1;
        m_eulerDeg.assign(scene ? scene->nodes.size() : 0, QVector3D());
    }
    if (scene && m_eulerDeg.size() != scene->nodes.size())
        m_eulerDeg.resize(scene->nodes.size());

    drawMenuBar(viewport, context, scene, renderer);

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float leftWidth = 308.0f;
    const float rightWidth = 336.0f;
    const float margin = 12.0f;
    const float top = 40.0f;
    const float sceneHeight = std::max(display.y * 0.64f - top - margin, 280.0f);

    placeWindow(margin, top, leftWidth, sceneHeight);
    if (m_showScene) {
        placeWindow(margin, top, leftWidth, sceneHeight);
        drawScenePanel(viewport, context, scene, renderer);
    }

    if (m_showInspector) {
        placeWindow(margin, top + sceneHeight + 8.0f, leftWidth,
                    std::max(display.y - (top + sceneHeight + 8.0f) - margin, 200.0f));
        drawInspectorPanel(viewport, scene);
    }

    const float rendererHeight = std::min(display.y * 0.52f, 452.0f);
    if (m_showRenderer) {
        placeWindow(display.x - rightWidth - margin, top, rightWidth, rendererHeight);
        drawRendererPanel(renderer, scene);
    }

    if (m_showPerformance) {
        placeWindow(display.x - rightWidth - margin, top + rendererHeight + 8.0f, rightWidth,
                    std::max(display.y - (top + rendererHeight + 8.0f) - margin, 160.0f));
        drawPerformancePanel(renderer, scene);
    }

    drawAboutWindow();

    if (m_applyLayout)
        m_applyLayout = false;
}

void EditorUi::drawMenuBar(GLViewport* viewport, ViewerContext* context, Scene* scene, SceneRenderer* renderer)
{
    if (!ImGui::BeginMainMenuBar())
        return;

    if (ImGui::BeginMenu(u8"文件")) {
        if (ImGui::MenuItem(u8"打开模型…")) {
            QTimer::singleShot(0, context->mainWindow, [context]() {
                const QString directory = QDir(TextureUtils::dataDir() + QStringLiteral("/gltf")).exists()
                                              ? TextureUtils::dataDir() + QStringLiteral("/gltf")
                                              : TextureUtils::dataDir();
                const QString file = QFileDialog::getOpenFileName(
                    context->mainWindow, QStringLiteral("打开模型"), directory,
                    QStringLiteral("3D 模型 (*.gltf *.glb *.obj)"));
                if (!file.isEmpty())
                    context->loadModel(file);
            });
        }
        if (ImGui::MenuItem(u8"重新加载", nullptr, false, !context->currentModelPath.isEmpty())) {
            const QString path = context->currentModelPath;
            QTimer::singleShot(0, context->mainWindow, [context, path]() { context->loadModel(path); });
        }
        if (ImGui::MenuItem(u8"关闭场景", nullptr, false, scene != nullptr || context->currentMesh != nullptr)) {
            QTimer::singleShot(0, context->mainWindow, [context]() { context->closeModel(); });
        }
        ImGui::Separator();
        if (ImGui::MenuItem(u8"退出"))
            QTimer::singleShot(0, context->mainWindow, [context]() { context->mainWindow->close(); });
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(u8"视图")) {
        ImGui::MenuItem(u8"场景面板", nullptr, &m_showScene);
        ImGui::MenuItem(u8"检查器", nullptr, &m_showInspector);
        ImGui::MenuItem(u8"渲染设置", nullptr, &m_showRenderer);
        ImGui::MenuItem(u8"性能分析", nullptr, &m_showPerformance);
        ImGui::Separator();
        if (ImGui::MenuItem(u8"重置窗口布局"))
            m_applyLayout = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(u8"相机")) {
        if (ImGui::MenuItem(u8"重置视角", "R"))
            viewport->frameScene();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(u8"帮助")) {
        ImGui::MenuItem(u8"关于", nullptr, &m_showAbout);
        ImGui::EndMenu();
    }

    if (scene && renderer) {
        ImGui::Separator();
        ImGui::TextDisabled(u8"%s  |  %d 节点 / %d 三角形", scene->name.toUtf8().constData(),
                            static_cast<int>(scene->nodes.size()),
                            scene->triangleCount());
    }
    ImGui::EndMainMenuBar();
}

void EditorUi::drawNodeTree(Scene* scene, int nodeIndex)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(scene->nodes.size()))
        return;
    const SceneNode& node = scene->nodes[static_cast<size_t>(nodeIndex)];

    ImGui::PushID(nodeIndex);
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (node.parent < 0)
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    if (node.children.empty())
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (m_selectedNode == nodeIndex)
        flags |= ImGuiTreeNodeFlags_Selected;

    QString label = node.name;
    if (!node.visible)
        label += QStringLiteral("（隐藏）");
    if (!node.meshes.empty())
        label += QStringLiteral("  [%1]").arg(node.meshes.size());

    const QByteArray labelUtf8 = label.toUtf8();
    const bool open = ImGui::TreeNodeEx("node", flags, "%s", labelUtf8.constData());
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        m_selectedNode = nodeIndex;
    if (open && !node.children.empty()) {
        for (int child : node.children)
            drawNodeTree(scene, child);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void EditorUi::drawScenePanel(GLViewport* viewport, ViewerContext* context, Scene* scene, SceneRenderer* renderer)
{
    (void)viewport;
    if (!ImGui::Begin(u8"场景", &m_showScene)) {
        ImGui::End();
        return;
    }

    if (!scene) {
        ImGui::TextUnformatted(u8"未加载 glTF 场景。");
        ImGui::Spacing();
        ImGui::TextWrapped(u8"通过 文件 → 打开模型… 加载 .gltf / .glb，或从左侧文件树/命令行打开。");
        if (context->currentMesh)
            ImGui::TextWrapped(u8"当前 OBJ 模型使用传统 Phong 渲染路径，PBR 编辑器面板仅对 glTF 场景生效。");
        ImGui::End();
        return;
    }

    ImGui::Text(u8"%s", scene->name.toUtf8().constData());
    const QString fileName = QFileInfo(scene->sourcePath).fileName();
    ImGui::TextDisabled(u8"%s", fileName.toUtf8().constData());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(u8"%s", scene->sourcePath.toUtf8().constData());
    ImGui::Separator();
    ImGui::Text(u8"节点 %d   网格 %d", static_cast<int>(scene->nodes.size()),
                static_cast<int>(scene->meshes.size()));
    ImGui::Text(u8"三角形 %s   顶点 %d", bytesText(scene->triangleCount()).toUtf8().constData(),
                scene->vertexCount());
    ImGui::Text(u8"材质 %d   纹理 %d   灯光 %d", static_cast<int>(scene->materials.size()),
                static_cast<int>(scene->textures.size()), static_cast<int>(scene->lights.size()));
    ImGui::Separator();

    if (m_envFiles.isEmpty())
        m_envFiles = TextureUtils::listImages(TextureUtils::dataDir() + QStringLiteral("/env"));
    if (renderer) {
        const QString current = renderer->environmentPath();
        ImGui::TextUnformatted(u8"环境贴图（IBL / 天空盒）");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##env", current.isEmpty() ? u8"关闭" : QFileInfo(current).fileName().toUtf8().constData())) {
            if (ImGui::Selectable(u8"关闭", current.isEmpty()))
                renderer->setEnvironmentPath(QString());
            for (const QString& file : m_envFiles) {
                const QByteArray name = QFileInfo(file).fileName().toUtf8();
                if (ImGui::Selectable(name.constData(), current == file))
                    renderer->setEnvironmentPath(file);
            }
            ImGui::EndCombo();
        }
    }
    ImGui::Separator();

    ImGui::TextUnformatted(u8"场景层次");
    ImGui::BeginChild("##tree", ImVec2(0, -2.0f), ImGuiChildFlags_Border);
    for (int root : scene->roots)
        drawNodeTree(scene, root);
    ImGui::EndChild();

    ImGui::End();
}

void EditorUi::drawInspectorPanel(GLViewport* viewport, Scene* scene)
{
    if (!ImGui::Begin(u8"检查器", &m_showInspector)) {
        ImGui::End();
        return;
    }

    if (!scene || m_selectedNode < 0 || m_selectedNode >= static_cast<int>(scene->nodes.size())) {
        ImGui::TextWrapped(u8"在场景面板中选择一个节点，即可编辑变换与材质。");
        ImGui::End();
        return;
    }

    SceneNode& node = scene->nodes[static_cast<size_t>(m_selectedNode)];
    if (m_lastInspected != m_selectedNode) {
        m_lastInspected = m_selectedNode;
        m_eulerDeg[static_cast<size_t>(m_selectedNode)] = node.rotation.toEulerAngles();
    }

    ImGui::Text(u8"%s", node.name.toUtf8().constData());
    ImGui::TextDisabled(u8"节点索引 %d", m_selectedNode);
    bool changed = false;
    changed |= ImGui::Checkbox(u8"可见", &node.visible);

    ImGui::SeparatorText(u8"变换");
    float translation[3] = {node.translation.x(), node.translation.y(), node.translation.z()};
    if (ImGui::DragFloat3(u8"位移", translation, 0.05f)) {
        node.translation = QVector3D(translation[0], translation[1], translation[2]);
        changed = true;
    }
    QVector3D* euler = &m_eulerDeg[static_cast<size_t>(m_selectedNode)];
    float rotation[3] = {euler->x(), euler->y(), euler->z()};
    if (ImGui::DragFloat3(u8"旋转°", rotation, 0.5f)) {
        *euler = QVector3D(rotation[0], rotation[1], rotation[2]);
        node.rotation = QQuaternion::fromEulerAngles(*euler);
        changed = true;
    }
    float scale[3] = {node.scale.x(), node.scale.y(), node.scale.z()};
    if (ImGui::DragFloat3(u8"缩放", scale, 0.01f, 0.001f, 1000.0f)) {
        node.scale = QVector3D(scale[0], scale[1], scale[2]);
        changed = true;
    }
    if (ImGui::Button(u8"聚焦到此节点")) {
        viewport->frameBounds(scene->nodeWorldCenter(m_selectedNode), scene->nodeWorldRadius(m_selectedNode));
    }

    if (changed) {
        scene->updateWorldTransforms();
        scene->computeBounds();
    }

    if (!node.meshes.empty())
        ImGui::SeparatorText(u8"网格与材质");
    for (int meshIndex : node.meshes) {
        if (meshIndex < 0 || meshIndex >= static_cast<int>(scene->meshes.size()))
            continue;
        SceneMesh& mesh = scene->meshes[static_cast<size_t>(meshIndex)];
        const QByteArray header = QStringLiteral("%1###mesh%2")
                                      .arg(mesh.name.isEmpty() ? QStringLiteral("网格")
                                                               : mesh.name)
                                      .arg(meshIndex)
                                      .toUtf8();
        ImGui::PushID(meshIndex);
        if (ImGui::CollapsingHeader(header.constData())) {
            ImGui::TextDisabled(u8"%d 顶点 / %d 三角形", mesh.vertexCount(), mesh.triangleCount());
            ImGui::TextDisabled(u8"包围盒 (%.2f, %.2f, %.2f) ~ (%.2f, %.2f, %.2f)",
                                mesh.aabbMin.x(), mesh.aabbMin.y(), mesh.aabbMin.z(),
                                mesh.aabbMax.x(), mesh.aabbMax.y(), mesh.aabbMax.z());

            int materialIndex = std::clamp(mesh.material, 0, static_cast<int>(scene->materials.size()) - 1);
            if (ImGui::BeginCombo(u8"材质", scene->materials[static_cast<size_t>(materialIndex)].name.toUtf8().constData())) {
                for (int i = 0; i < static_cast<int>(scene->materials.size()); ++i) {
                    const bool selected = i == materialIndex;
                    if (ImGui::Selectable(scene->materials[static_cast<size_t>(i)].name.toUtf8().constData(), selected)) {
                        mesh.material = i;
                        materialIndex = i;
                    }
                }
                ImGui::EndCombo();
            }

            SceneMaterial& material = scene->materials[static_cast<size_t>(materialIndex)];
            float baseColor[4] = {material.baseColorFactor.x(), material.baseColorFactor.y(),
                                  material.baseColorFactor.z(), material.baseColorFactor.w()};
            if (ImGui::ColorEdit4(u8"基础色", baseColor, ImGuiColorEditFlags_AlphaBar))
                material.baseColorFactor = QVector4D(baseColor[0], baseColor[1], baseColor[2], baseColor[3]);
            ImGui::DragFloat(u8"金属度", &material.metallicFactor, 0.005f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat(u8"粗糙度", &material.roughnessFactor, 0.005f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat(u8"法线强度", &material.normalScale, 0.01f, 0.0f, 4.0f, "%.2f");
            ImGui::DragFloat(u8"AO 强度", &material.occlusionStrength, 0.01f, 0.0f, 1.0f, "%.2f");
            float emissive[3] = {material.emissiveFactor.x(), material.emissiveFactor.y(), material.emissiveFactor.z()};
            if (ImGui::ColorEdit3(u8"自发光", emissive))
                material.emissiveFactor = QVector3D(emissive[0], emissive[1], emissive[2]);
            ImGui::DragFloat(u8"自发光强度", &material.emissiveStrength, 0.01f, 0.0f, 100.0f, "%.2f");

            const char* alphaMode = material.alphaBlend ? u8"混合" : (material.alphaMask ? u8"遮罩" : u8"不透明");
            ImGui::TextDisabled(u8"Alpha: %s   双面: %s", alphaMode, material.doubleSided ? u8"是" : u8"否");

            auto textureLabel = [&](int index) -> QString {
                if (index < 0 || index >= static_cast<int>(scene->textures.size()))
                    return QStringLiteral("无");
                const SceneTexture& texture = scene->textures[static_cast<size_t>(index)];
                if (texture.image.isNull())
                    return QStringLiteral("#%1（解码失败）").arg(index);
                return QStringLiteral("#%1  %2x%3").arg(index)
                    .arg(texture.image.width()).arg(texture.image.height());
            };
            ImGui::TextDisabled(u8"基础色贴图: %s", textureLabel(material.baseColorTex).toUtf8().constData());
            ImGui::TextDisabled(u8"金属粗糙: %s", textureLabel(material.metallicRoughnessTex).toUtf8().constData());
            ImGui::TextDisabled(u8"法线贴图: %s", textureLabel(material.normalTex).toUtf8().constData());
            ImGui::TextDisabled(u8"AO 贴图: %s", textureLabel(material.occlusionTex).toUtf8().constData());
            ImGui::TextDisabled(u8"自发光贴图: %s", textureLabel(material.emissiveTex).toUtf8().constData());
        }
        ImGui::PopID();
    }

    ImGui::End();
}

void EditorUi::drawRendererPanel(SceneRenderer* renderer, Scene* scene)
{
    if (!ImGui::Begin(u8"渲染设置", &m_showRenderer)) {
        ImGui::End();
        return;
    }

    if (!renderer) {
        ImGui::TextUnformatted(u8"渲染器未初始化。");
        ImGui::End();
        return;
    }
    RenderSettings& settings = renderer->settings();

    ImGui::SeparatorText(u8"曝光与色调");
    ImGui::DragFloat(u8"曝光", &settings.exposure, 0.01f, 0.05f, 6.0f, "%.2f");
    ImGui::DragFloat(u8"环境强度", &settings.envIntensity, 0.01f, 0.0f, 3.0f, "%.2f");
    ImGui::Checkbox(u8"直接光照", &settings.directLighting);

    ImGui::SeparatorText(u8"主光（太阳）");
    ImGui::DragFloat(u8"方位角", &settings.sunAzimuth, 0.5f, 0.0f, 360.0f, "%.1f°");
    ImGui::DragFloat(u8"高度角", &settings.sunElevation, 0.5f, 2.0f, 89.0f, "%.1f°");
    ImGui::DragFloat(u8"强度", &settings.sunIntensity, 0.02f, 0.0f, 12.0f, "%.2f");
    float sunColor[3] = {settings.sunColor.x(), settings.sunColor.y(), settings.sunColor.z()};
    if (ImGui::ColorEdit3(u8"颜色", sunColor))
        settings.sunColor = QVector3D(sunColor[0], sunColor[1], sunColor[2]);

    ImGui::SeparatorText(u8"阴影贴图");
    ImGui::Checkbox(u8"启用阴影", &settings.shadows);
    ImGui::SliderFloat(u8"PCF 半径", &settings.shadowSoftness, 1.0f, 3.0f, "%.0f");
    ImGui::DragFloat(u8"深度偏移", &settings.shadowBias, 0.0001f, 0.0002f, 0.02f, "%.4f");

    ImGui::SeparatorText(u8"场景显示");
    ImGui::Checkbox(u8"天空盒", &settings.skybox);
    ImGui::Checkbox(u8"地面网格", &settings.grid);
    ImGui::Checkbox(u8"显示选中框", &settings.showSelection);

    ImGui::SeparatorText(u8"调试视图");
    ImGui::Combo(u8"##debug", &settings.debugView, kDebugViewNames, IM_ARRAYSIZE(kDebugViewNames));

    ImGui::Spacing();
    if (ImGui::Button(u8"恢复默认设置"))
        settings = RenderSettings();

    if (!scene)
        ImGui::TextDisabled(u8"提示：以上设置仅对 glTF（PBR）场景生效。");
    ImGui::End();
}

void EditorUi::drawPerformancePanel(SceneRenderer* renderer, Scene* scene)
{
    if (!ImGui::Begin(u8"性能分析", &m_showPerformance)) {
        ImGui::End();
        return;
    }

    if (!renderer) {
        ImGui::TextUnformatted(u8"渲染器未初始化。");
        ImGui::End();
        return;
    }
    const FrameStats& stats = renderer->stats();

    const ImVec4 fpsColor = stats.fps >= 55.0f ? ImVec4(0.45f, 0.85f, 0.45f, 1.0f)
                                               : (stats.fps >= 30.0f ? ImVec4(0.95f, 0.80f, 0.35f, 1.0f)
                                                                     : ImVec4(0.95f, 0.40f, 0.35f, 1.0f));
    ImGui::TextColored(fpsColor, u8"FPS %.1f", stats.fps);
    ImGui::SameLine();
    ImGui::TextDisabled(u8"|  帧耗时 %.2f ms", stats.cpuMs);

    ImGui::Text(u8"CPU：%.2f ms", stats.cpuMs);
    ImGui::Text(u8"GPU 阴影通道：%.2f ms", stats.gpuShadowMs);
    ImGui::Text(u8"GPU 主通道：%.2f ms", stats.gpuMainMs);
    ImGui::Separator();
    ImGui::Text(u8"Draw Call：%d（阴影 %d）", stats.drawCalls, stats.shadowDrawCalls);
    ImGui::Text(u8"三角形：%lld", stats.triangles);
    ImGui::Text(u8"帧缓冲：%d x %d", stats.framebufferWidth, stats.framebufferHeight);
    ImGui::TextDisabled(u8"平均 %.2f / 最小 %.2f / 最大 %.2f ms", stats.avgMs, stats.minMs, stats.maxMs);

    float values[FrameStats::kHistorySize];
    const int count = std::min(stats.historyCount, FrameStats::kHistorySize);
    const int start = (stats.historyOffset - count + FrameStats::kHistorySize) % FrameStats::kHistorySize;
    for (int i = 0; i < count; ++i)
        values[i] = static_cast<float>(stats.history[(start + i) % FrameStats::kHistorySize]);
    const float scaleMax = std::max(33.3f, static_cast<float>(stats.maxMs) * 1.25f);
    ImGui::PlotLines("##frameMs", values, count, 0, u8"帧耗时 (ms)", 0.0f, scaleMax, ImVec2(-1.0f, 86.0f));

    if (!scene)
        ImGui::TextDisabled(u8"GPU 计时仅在 glTF（PBR）场景中可用。");
    ImGui::End();
}

void EditorUi::drawAboutWindow()
{
    if (!m_showAbout)
        return;
    ImGui::SetNextWindowSize(ImVec2(430, 260), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(u8"关于", &m_showAbout)) {
        ImGui::TextUnformatted(u8"3D 渲染器 / 场景编辑器");
        ImGui::Separator();
        ImGui::TextWrapped(u8"Qt 6 + OpenGL 3.3 的小型 glTF 渲染器：PBR 金属度-粗糙度工作流、"
                           u8"方向光阴影贴图、HDR + ACES 色调映射、环境贴图 IBL。");
        ImGui::Spacing();
        ImGui::BulletText(u8"左键拖拽：环绕相机");
        ImGui::BulletText(u8"右键/中键拖拽：平移");
        ImGui::BulletText(u8"滚轮：缩放");
        ImGui::BulletText(u8"R：重置视角");
        ImGui::Spacing();
        ImGui::TextDisabled(u8"第三方：cgltf (MIT)、Dear ImGui (MIT)");
        ImGui::TextDisabled(u8"示例模型：Khronos glTF Sample Assets (CC BY 4.0)");
    }
    ImGui::End();
}
