#include "SceneEditor.h"

#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>

#include <cfloat>
#include <cmath>

#include "GLViewport.h"
#include "GltfScene.h"
#include "imgui.h"

namespace {

constexpr const char* kSidecarFormat = "viewer3d.scene/1";

// float 转 JSON 时四舍五入到 6 位小数：否则 0.96f 会写成 0.9599999785423279
double jsonNumber(float v)
{
    return std::round(double(v) * 1e6) / 1e6;
}

QJsonArray vec3ToJson(const QVector3D& v)
{
    return QJsonArray{jsonNumber(v.x()), jsonNumber(v.y()), jsonNumber(v.z())};
}

QVector3D jsonToVec3(const QJsonValue& value, const QVector3D& fallback)
{
    const QJsonArray a = value.toArray();
    if (a.size() < 3)
        return fallback;
    return QVector3D(float(a.at(0).toDouble()), float(a.at(1).toDouble()), float(a.at(2).toDouble()));
}

const char* alphaModeName(gltf::AlphaMode mode)
{
    switch (mode) {
    case gltf::AlphaMode::Mask: return "MASK";
    case gltf::AlphaMode::Blend: return "BLEND";
    default: return "OPAQUE";
    }
}

gltf::AlphaMode alphaModeFromName(const QString& name)
{
    if (name == QLatin1String("MASK"))
        return gltf::AlphaMode::Mask;
    if (name == QLatin1String("BLEND"))
        return gltf::AlphaMode::Blend;
    return gltf::AlphaMode::Opaque;
}

QJsonObject lightToJson(const SceneLight& light)
{
    QJsonObject o;
    o.insert("direction", vec3ToJson(light.direction));
    o.insert("color", vec3ToJson(light.color));
    o.insert("intensity", jsonNumber(light.intensity));
    o.insert("castShadow", light.castShadow);
    o.insert("shadowMapSize", light.shadowMapSize);
    o.insert("normalOffsetScale", jsonNumber(light.normalOffsetScale));
    o.insert("depthBias", jsonNumber(light.depthBias));
    return o;
}

void lightFromJson(const QJsonObject& o, SceneLight& light)
{
    light.direction = jsonToVec3(o.value("direction"), light.direction);
    light.color = jsonToVec3(o.value("color"), light.color);
    if (o.contains("intensity"))
        light.intensity = float(o.value("intensity").toDouble());
    light.castShadow = o.value("castShadow").toBool(light.castShadow);
    light.shadowMapSize = o.value("shadowMapSize").toInt(light.shadowMapSize);
    light.normalOffsetScale = float(o.value("normalOffsetScale").toDouble(light.normalOffsetScale));
    light.depthBias = float(o.value("depthBias").toDouble(light.depthBias));
}

QJsonObject renderToJson(const SceneRenderSettings& s)
{
    QJsonObject o;
    o.insert("exposure", jsonNumber(s.exposure));
    o.insert("showGround", s.showGround);
    o.insert("showGrid", s.showGrid);
    o.insert("gridCell", jsonNumber(s.gridCell));
    o.insert("wireframe", s.wireframe);
    o.insert("envIntensity", jsonNumber(s.envIntensity));
    o.insert("showSelectionBounds", s.showSelectionBounds);
    return o;
}

void renderFromJson(const QJsonObject& o, SceneRenderSettings& s)
{
    s.exposure = float(o.value("exposure").toDouble(s.exposure));
    s.showGround = o.value("showGround").toBool(s.showGround);
    s.showGrid = o.value("showGrid").toBool(s.showGrid);
    s.gridCell = float(o.value("gridCell").toDouble(s.gridCell));
    s.wireframe = o.value("wireframe").toBool(s.wireframe);
    s.envIntensity = float(o.value("envIntensity").toDouble(s.envIntensity));
    s.showSelectionBounds = o.value("showSelectionBounds").toBool(s.showSelectionBounds);
}

QJsonObject materialToJson(const gltf::Material& m)
{
    QJsonObject o;
    o.insert("name", m.name);
    QJsonArray base;
    for (int k = 0; k < 4; ++k)
        base.append(jsonNumber(m.baseColorFactor[k]));
    o.insert("baseColorFactor", base);
    o.insert("metallicFactor", jsonNumber(m.metallicFactor));
    o.insert("roughnessFactor", jsonNumber(m.roughnessFactor));
    o.insert("emissiveFactor", vec3ToJson(QVector3D(m.emissiveFactor[0], m.emissiveFactor[1], m.emissiveFactor[2])));
    o.insert("doubleSided", m.doubleSided);
    o.insert("alphaMode", QLatin1String(alphaModeName(m.alphaMode)));
    o.insert("alphaCutoff", jsonNumber(m.alphaCutoff));
    o.insert("normalScale", jsonNumber(m.normalScale));
    return o;
}

void materialFromJson(const QJsonObject& o, gltf::Material& m)
{
    const QJsonArray base = o.value("baseColorFactor").toArray();
    if (base.size() == 4)
        for (int k = 0; k < 4; ++k)
            m.baseColorFactor[k] = float(base.at(k).toDouble());
    m.metallicFactor = float(o.value("metallicFactor").toDouble(m.metallicFactor));
    m.roughnessFactor = float(o.value("roughnessFactor").toDouble(m.roughnessFactor));
    const QVector3D emissive = jsonToVec3(o.value("emissiveFactor"), QVector3D());
    for (int k = 0; k < 3; ++k)
        m.emissiveFactor[k] = emissive[k];
    m.doubleSided = o.value("doubleSided").toBool(m.doubleSided);
    m.alphaMode = alphaModeFromName(o.value("alphaMode").toString());
    m.alphaCutoff = float(o.value("alphaCutoff").toDouble(m.alphaCutoff));
    m.normalScale = float(o.value("normalScale").toDouble(m.normalScale));
}

// ImGui::PlotLines 的数据源：环形缓冲按"最旧 -> 最新"顺序读取
struct Series {
    const float* data;
    int count;
    int offset;
};

float plotGetter(void* userData, int index)
{
    const auto* series = static_cast<Series*>(userData);
    return series->data[size_t((series->offset + index) % FrameProfiler::kHistory)];
}

} // namespace

SceneEditor::SceneEditor(GLViewport* viewport) : m_viewport(viewport), m_renderer(viewport->sceneRenderer()) {}

SceneEditor::~SceneEditor() = default;

void SceneEditor::setScene(std::shared_ptr<gltf::GltfScene> scene, const QString& path,
                           const QStringList& warnings, double loadMilliseconds)
{
    m_scene = std::move(scene);
    m_scenePath = path;
    m_warnings = warnings;
    m_loadMs = loadMilliseconds;
    m_selected = -1;
    m_dirty = false;
    m_renderer.setSelectedNode(-1);
    if (m_scene) {
        const QString sidecar = sidecarPath();
        if (QFileInfo::exists(sidecar) && loadSidecar(sidecar))
            log(QStringLiteral("[编辑器] 已恢复上次的场景编辑: %1").arg(QFileInfo(sidecar).fileName()));
    }
}

void SceneEditor::frameSelected()
{
    if (!m_scene || m_selected < 0 || m_selected >= int(m_scene->nodes().size()))
        return;
    QVector3D min;
    QVector3D max;
    m_scene->subtreeBounds(m_selected, &min, &max);
    const QVector3D center = (min + max) * 0.5f;
    const float radius = qMax(0.01f, (max - min).length() * 0.5f);
    m_viewport->camera().frame(center, radius,
                               m_viewport->height() > 0 ? float(m_viewport->width()) / float(m_viewport->height()) : 1.0f);
    m_viewport->update();
}

void SceneEditor::selectNode(int nodeIndex)
{
    m_selected = nodeIndex;
    m_renderer.setSelectedNode(nodeIndex);
}

void SceneEditor::markEdited()
{
    m_dirty = true;
    m_renderer.notifySceneEdited();
}

void SceneEditor::deferAction(std::function<void()> action)
{
    m_postDrawActions.push_back(std::move(action));
}

void SceneEditor::runPostDrawActions()
{
    std::vector<std::function<void()>> actions;
    actions.swap(m_postDrawActions);
    for (const auto& action : actions)
        action();
}

void SceneEditor::log(const QString& text)
{
    if (m_log)
        m_log(text);
}

void SceneEditor::openSceneDialog()
{
    const QString start = m_scenePath.isEmpty() ? QString() : QFileInfo(m_scenePath).absolutePath();
    const QString path = QFileDialog::getOpenFileName(
        m_viewport, QStringLiteral("打开 glTF 场景"), start, QStringLiteral("glTF 场景 (*.gltf *.glb)"));
    if (!path.isEmpty() && m_loadScene && !m_loadScene(path))
        log(QStringLiteral("[编辑器] 无法加载: %1").arg(path));
}

void SceneEditor::reloadScene()
{
    if (!m_scenePath.isEmpty() && m_loadScene)
        m_loadScene(m_scenePath);
}

QString SceneEditor::sidecarPath() const
{
    return m_scenePath + QStringLiteral(".scene.json");
}

bool SceneEditor::save()
{
    if (!m_scene)
        return false;
    return writeSidecar(sidecarPath());
}

bool SceneEditor::saveAs()
{
    if (!m_scene)
        return false;
    const QString path = QFileDialog::getSaveFileName(
        m_viewport, QStringLiteral("保存场景编辑"), sidecarPath(), QStringLiteral("场景编辑 (*.scene.json)"));
    if (path.isEmpty())
        return false;
    return writeSidecar(path);
}

bool SceneEditor::writeSidecar(const QString& path)
{
    QJsonObject root;
    root.insert("format", QLatin1String(kSidecarFormat));
    root.insert("source", QFileInfo(m_scenePath).fileName());
    root.insert("light", lightToJson(m_renderer.light()));
    root.insert("render", renderToJson(m_renderer.settings()));

    QJsonArray nodes;
    for (const gltf::Node& node : m_scene->nodes()) {
        QJsonObject o;
        o.insert("translation", vec3ToJson(node.translation));
        o.insert("rotation", QJsonArray{jsonNumber(node.rotation.x()), jsonNumber(node.rotation.y()),
                                        jsonNumber(node.rotation.z()), jsonNumber(node.rotation.scalar())});
        o.insert("scale", vec3ToJson(node.scale));
        o.insert("visible", node.visible);
        nodes.append(o);
    }
    root.insert("nodes", nodes);

    QJsonArray materials;
    for (const gltf::Material& material : m_scene->materials())
        materials.append(materialToJson(material));
    root.insert("materials", materials);

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        log(QStringLiteral("[编辑器] 保存失败，无法写入: %1").arg(path));
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    m_dirty = false;
    log(QStringLiteral("[编辑器] 场景编辑已保存: %1").arg(QFileInfo(path).fileName()));
    return true;
}

bool SceneEditor::loadSidecar(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    const QJsonObject root = doc.object();
    lightFromJson(root.value("light").toObject(), m_renderer.light());
    renderFromJson(root.value("render").toObject(), m_renderer.settings());

    const QJsonArray nodes = root.value("nodes").toArray();
    if (nodes.size() == int(m_scene->nodes().size())) {
        for (int i = 0; i < nodes.size(); ++i) {
            const QJsonObject o = nodes.at(i).toObject();
            gltf::Node& node = m_scene->nodes()[size_t(i)];
            node.translation = jsonToVec3(o.value("translation"), node.translation);
            const QJsonArray rot = o.value("rotation").toArray();
            if (rot.size() == 4)
                node.rotation = QQuaternion(float(rot.at(3).toDouble()), float(rot.at(0).toDouble()),
                                            float(rot.at(1).toDouble()), float(rot.at(2).toDouble()));
            node.scale = jsonToVec3(o.value("scale"), node.scale);
            node.visible = o.value("visible").toBool(node.visible);
        }
        m_renderer.notifySceneEdited();
    }
    const QJsonArray materials = root.value("materials").toArray();
    if (materials.size() == int(m_scene->materials().size()))
        for (int i = 0; i < materials.size(); ++i)
            materialFromJson(materials.at(i).toObject(), m_scene->materials()[size_t(i)]);
    return true;
}

// ---------------- 界面 ----------------

void SceneEditor::draw()
{
    drawMainMenu();
    drawHierarchy();
    drawInspector();
    drawLighting();
    drawRendererSettings();
    drawProfiler();
    drawSceneInfo();
}

void SceneEditor::drawMainMenu()
{
    if (!ImGui::BeginMainMenuBar())
        return;
    if (ImGui::BeginMenu("文件")) {
        if (ImGui::MenuItem("打开 glTF 场景...", "Ctrl+O"))
            deferAction([this] { openSceneDialog(); });
        if (ImGui::MenuItem("重新加载", nullptr, false, m_scene != nullptr))
            deferAction([this] { reloadScene(); });
        if (ImGui::MenuItem("保存编辑", "Ctrl+S", false, m_scene != nullptr))
            save();
        if (ImGui::MenuItem("编辑另存为...", nullptr, false, m_scene != nullptr))
            deferAction([this] { saveAs(); });
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("窗口")) {
        ImGui::MenuItem("场景层级", nullptr, &m_window.hierarchy);
        ImGui::MenuItem("属性", nullptr, &m_window.inspector);
        ImGui::MenuItem("光照与环境", nullptr, &m_window.lighting);
        ImGui::MenuItem("渲染设置", nullptr, &m_window.renderer);
        ImGui::MenuItem("帧耗时分析", nullptr, &m_window.profiler);
        ImGui::MenuItem("场景信息", nullptr, &m_window.info);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("帮助")) {
        if (ImGui::BeginMenu("操作说明")) {
            ImGui::TextUnformatted(u8"左键拖动：旋转视角\n右键 / 中键拖动：平移\n滚轮：缩放\n"
                                   u8"F：聚焦选中节点\nCtrl+S：保存场景编辑\n"
                                   u8"鼠标在编辑器窗口内时不会带动相机；\n"
                                   u8"文件树点击 .gltf/.glb，或把文件拖进视口即可加载。");
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    ImGui::EndMainMenuBar();
}

void SceneEditor::drawHierarchy()
{
    if (!m_window.hierarchy)
        return;
    ImGui::SetNextWindowPos(ImVec2(12.0f, 30.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(280.0f, 300.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("场景层级", &m_window.hierarchy)) {
        ImGui::End();
        return;
    }
    if (!m_scene) {
        ImGui::TextDisabled("尚未加载场景");
        ImGui::End();
        return;
    }
    if (ImGui::SmallButton("全部展开"))
        m_forceOpenAll = true;
    for (int root : m_scene->roots())
        drawNodeTree(root, m_forceOpenAll);
    m_forceOpenAll = false;
    ImGui::End();
}

void SceneEditor::drawNodeTree(int nodeIndex, bool forceOpen)
{
    gltf::Node& node = m_scene->nodes()[size_t(nodeIndex)];
    ImGui::PushID(nodeIndex);

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    const bool isLeaf = node.children.empty();
    if (isLeaf)
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (nodeIndex == m_selected)
        flags |= ImGuiTreeNodeFlags_Selected;
    if (forceOpen && !isLeaf)
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);

    const QByteArray name = node.name.toUtf8();
    const bool open = ImGui::TreeNodeEx(
        "node", flags, "%s %s%s", node.mesh >= 0 ? "[网格]" : "[组]", name.constData(),
        node.visible ? "" : "  (隐藏)");
    if (ImGui::IsItemClicked())
        selectNode(nodeIndex);
    if (ImGui::BeginPopupContextItem("node-menu")) {
        if (ImGui::MenuItem("聚焦 (F)"))
            frameSelected();
        if (ImGui::MenuItem(node.visible ? "隐藏" : "显示")) {
            node.visible = !node.visible;
            markEdited();
        }
        if (ImGui::MenuItem("重置变换")) {
            node.translation = QVector3D();
            node.rotation = QQuaternion();
            node.scale = QVector3D(1.0f, 1.0f, 1.0f);
            markEdited();
        }
        ImGui::EndPopup();
    }
    if (open && !isLeaf) {
        for (int child : node.children)
            drawNodeTree(child, forceOpen);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void SceneEditor::drawInspector()
{
    if (!m_window.inspector)
        return;
    ImGui::SetNextWindowPos(ImVec2(304.0f, 30.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(300.0f, 300.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("属性", &m_window.inspector)) {
        ImGui::End();
        return;
    }
    if (!m_scene || m_selected < 0) {
        ImGui::TextDisabled("在“场景层级”中点击一个节点");
        ImGui::End();
        return;
    }
    gltf::Node& node = m_scene->nodes()[size_t(m_selected)];
    const QByteArray name = node.name.toUtf8();
    ImGui::TextUnformatted(name.constData());
    ImGui::SameLine();
    if (ImGui::SmallButton("聚焦 (F)"))
        frameSelected();
    ImGui::SameLine();
    if (ImGui::SmallButton("重置变换")) {
        node.translation = QVector3D();
        node.rotation = QQuaternion();
        node.scale = QVector3D(1.0f, 1.0f, 1.0f);
        markEdited();
    }
    bool visible = node.visible;
    if (ImGui::Checkbox("可见", &visible)) {
        node.visible = visible;
        markEdited();
    }
    ImGui::Separator();
    ImGui::TextUnformatted("变换");
    float translation[3] = {node.translation.x(), node.translation.y(), node.translation.z()};
    if (ImGui::DragFloat3("位置", translation, 0.01f)) {
        node.translation = QVector3D(translation[0], translation[1], translation[2]);
        markEdited();
    }
    const QVector3D euler = node.rotation.toEulerAngles();
    float rotation[3] = {euler.x(), euler.y(), euler.z()};
    if (ImGui::DragFloat3("旋转（度）", rotation, 0.5f)) {
        node.rotation = QQuaternion::fromEulerAngles(rotation[0], rotation[1], rotation[2]);
        markEdited();
    }
    float scale[3] = {node.scale.x(), node.scale.y(), node.scale.z()};
    if (ImGui::DragFloat3("缩放", scale, 0.01f)) {
        node.scale = QVector3D(scale[0], scale[1], scale[2]);
        markEdited();
    }

    if (node.mesh >= 0 && node.mesh < int(m_scene->meshes().size())) {
        const gltf::Mesh& mesh = m_scene->meshes()[size_t(node.mesh)];
        int vertices = 0;
        int triangles = 0;
        for (const gltf::Primitive& prim : mesh.primitives) {
            vertices += prim.vertexCount;
            triangles += prim.indices.empty() ? prim.vertexCount / 3 : int(prim.indices.size() / 3);
        }
        const QByteArray meshName = mesh.name.toUtf8();
        ImGui::Separator();
        ImGui::Text("网格：%s", meshName.constData());
        ImGui::Text("图元 %d   顶点 %d   三角形 %d", int(mesh.primitives.size()), vertices, triangles);
        for (size_t i = 0; i < mesh.primitives.size(); ++i) {
            const int material = mesh.primitives[i].material;
            if (material >= 0 && material < int(m_scene->materials().size()))
                drawMaterialEditor(material, int(i));
        }
    }
    ImGui::End();
}

void SceneEditor::drawMaterialEditor(int materialIndex, int primitiveIndex)
{
    gltf::Material& material = m_scene->materials()[size_t(materialIndex)];
    const QByteArray name = material.name.toUtf8();
    ImGui::PushID(materialIndex);
    if (ImGui::TreeNode("material", "材质 %d：%s", primitiveIndex + 1, name.constData())) {
        if (ImGui::ColorEdit4("基础色 (RGBA)", material.baseColorFactor))
            m_dirty = true;
        if (ImGui::SliderFloat("金属度", &material.metallicFactor, 0.0f, 1.0f, "%.2f"))
            m_dirty = true;
        if (ImGui::SliderFloat("粗糙度", &material.roughnessFactor, 0.05f, 1.0f, "%.2f"))
            m_dirty = true;
        if (ImGui::ColorEdit3("自发光", material.emissiveFactor))
            m_dirty = true;
        int mode = int(material.alphaMode);
        const char* modes[] = {"不透明 OPAQUE", "裁切 MASK", "混合 BLEND"};
        if (ImGui::Combo("透明模式", &mode, modes, 3)) {
            material.alphaMode = gltf::AlphaMode(mode);
            m_dirty = true;
        }
        if (material.alphaMode == gltf::AlphaMode::Mask
            && ImGui::SliderFloat("Alpha 阈值", &material.alphaCutoff, 0.0f, 1.0f, "%.2f"))
            m_dirty = true;
        if (ImGui::Checkbox("双面渲染", &material.doubleSided))
            m_dirty = true;
        if (ImGui::SliderFloat("法线强度", &material.normalScale, 0.0f, 2.0f, "%.2f"))
            m_dirty = true;
        ImGui::TextDisabled("贴图  基础色:%s  金属度/粗糙度:%s  法线:%s  自发光:%s",
                            material.baseColorTexture >= 0 ? "有" : "无",
                            material.metallicRoughnessTexture >= 0 ? "有" : "无",
                            material.normalTexture >= 0 ? "有" : "无",
                            material.emissiveTexture >= 0 ? "有" : "无");
        if (ImGui::SmallButton("恢复默认材质参数")) {
            const QString keepName = material.name;
            material = gltf::Material();
            material.name = keepName;
            m_dirty = true;
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void SceneEditor::drawLighting()
{
    if (!m_window.lighting)
        return;
    ImGui::SetNextWindowPos(ImVec2(12.0f, 338.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(280.0f, 258.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("光照与环境", &m_window.lighting)) {
        ImGui::End();
        return;
    }
    SceneLight& light = m_renderer.light();
    float direction[3] = {light.direction.x(), light.direction.y(), light.direction.z()};
    if (ImGui::DragFloat3("光源方向（指向光源）", direction, 0.01f)) {
        light.direction = QVector3D(direction[0], direction[1], direction[2]);
        if (light.direction.lengthSquared() > 1e-8f)
            light.direction.normalize();
        m_dirty = true;
    }
    float color[3] = {light.color.x(), light.color.y(), light.color.z()};
    if (ImGui::ColorEdit3("光源颜色", color)) {
        light.color = QVector3D(color[0], color[1], color[2]);
        m_dirty = true;
    }
    if (ImGui::SliderFloat("强度", &light.intensity, 0.0f, 10.0f, "%.2f"))
        m_dirty = true;
    ImGui::TextDisabled("预设：");
    ImGui::SameLine();
    if (ImGui::SmallButton("正午")) {
        light.direction = QVector3D(0.2f, 1.0f, 0.3f);
        light.color = QVector3D(1.0f, 0.98f, 0.95f);
        light.intensity = 4.0f;
        m_dirty = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("午后")) {
        light.direction = QVector3D(0.6f, 0.6f, 0.4f);
        light.color = QVector3D(1.0f, 0.92f, 0.80f);
        light.intensity = 3.0f;
        m_dirty = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("黄昏")) {
        light.direction = QVector3D(0.8f, 0.25f, 0.5f);
        light.color = QVector3D(1.0f, 0.62f, 0.38f);
        light.intensity = 2.4f;
        m_dirty = true;
    }
    ImGui::Separator();
    ImGui::TextUnformatted("阴影");
    if (ImGui::Checkbox("投射阴影", &light.castShadow))
        m_dirty = true;
    static const int kSizes[] = {1024, 2048, 4096};
    // 每个字面量单独写："\02048" 会被编译器当成八进制转义 \020 再接 48
    static const char* kSizeNames = "1024\0" "2048\0" "4096\0";
    int sizeIndex = 1;
    for (int i = 0; i < 3; ++i)
        if (kSizes[i] == light.shadowMapSize)
            sizeIndex = i;
    if (ImGui::Combo("阴影贴图尺寸", &sizeIndex, kSizeNames)) {
        light.shadowMapSize = kSizes[sizeIndex];
        m_dirty = true;
    }
    if (ImGui::SliderFloat("法线偏移（纹素）", &light.normalOffsetScale, 0.0f, 5.0f, "%.2f"))
        m_dirty = true;
    if (ImGui::SliderFloat("深度偏移", &light.depthBias, 0.0f, 0.01f, "%.4f"))
        m_dirty = true;
    ImGui::TextDisabled("阴影边缘闪烁：加大法线偏移；阴影离开物体：减小偏移");

    ImGui::Separator();
    ImGui::TextUnformatted("环境光");
    if (ImGui::SliderFloat("环境贴图强度", &m_renderer.settings().envIntensity, 0.0f, 3.0f, "%.2f"))
        m_dirty = true;
    ImGui::Text("环境：%s", m_viewport->hasEnvironmentMap() ? "全景图立方体贴图（近似 IBL）" : "无，使用半球环境光");
    ImGui::End();
}

void SceneEditor::drawRendererSettings()
{
    if (!m_window.renderer)
        return;
    ImGui::SetNextWindowPos(ImVec2(304.0f, 338.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 258.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("渲染设置", &m_window.renderer)) {
        ImGui::End();
        return;
    }
    SceneRenderSettings& settings = m_renderer.settings();
    if (ImGui::SliderFloat("曝光", &settings.exposure, 0.1f, 4.0f, "%.2f"))
        m_dirty = true;
    if (ImGui::Checkbox("地面（接收阴影）", &settings.showGround))
        m_dirty = true;
    if (ImGui::Checkbox("线框模式", &settings.wireframe))
        m_dirty = true;
    if (ImGui::Checkbox("网格地面", &settings.showGrid))
        m_dirty = true;
    if (settings.showGrid && ImGui::SliderFloat("网格单元", &settings.gridCell, 0.1f, 10.0f, "%.2f"))
        m_dirty = true;
    if (ImGui::Checkbox("选中物体包围框", &settings.showSelectionBounds))
        m_dirty = true;
    bool skybox = m_viewport->skyboxVisible();
    if (ImGui::Checkbox("天空盒背景（需先启用环境映射）", &skybox))
        m_viewport->setSkyboxVisible(skybox);
    if (ImGui::Button("相机对准整个场景"))
        m_viewport->frameCurrentContent();
    ImGui::End();
}

void SceneEditor::drawProfiler()
{
    if (!m_window.profiler)
        return;
    const FrameProfiler& profiler = m_renderer.profiler();
    const ImGuiIO& io = ImGui::GetIO();
    // 右上角：宽度固定，贴着视口右边缘
    const float panelWidth = 440.0f;
    ImGui::SetNextWindowPos(ImVec2(qMax(700.0f, io.DisplaySize.x - panelWidth - 12.0f), 30.0f),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelWidth, 300.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("帧耗时分析", &m_window.profiler)) {
        ImGui::End();
        return;
    }

    const FrameProfiler::Stats cpu = profiler.cpuStats();
    const FrameProfiler::Stats gpu = profiler.gpuStats();
    const float fps = cpu.avg > 0.0f ? 1000.0f / cpu.avg : 0.0f;
    ImGui::Text("FPS %.1f    历史窗口 %d 帧", fps, profiler.historySize());
    ImGui::Text("CPU 帧  最新 %6.2f ms   平均 %6.2f   P95 %6.2f   最大 %6.2f",
                profiler.lastCpuFrameMs(), cpu.avg, cpu.p95, cpu.max);
    if (profiler.gpuTimingAvailable()) {
        ImGui::Text("GPU 帧  最新 %6.2f ms   平均 %6.2f   P95 %6.2f   最大 %6.2f",
                    profiler.lastGpuFrameMs(), gpu.avg, gpu.p95, gpu.max);
    } else {
        ImGui::TextDisabled("GPU 计时不可用（上下文不支持 GL_TIMESTAMP 查询）");
    }

    Series cpuSeries{profiler.cpuHistory(), profiler.historySize(), profiler.historyOffset()};
    Series gpuSeries{profiler.gpuHistory(), profiler.historySize(), profiler.historyOffset()};
    ImGui::PlotLines("##cpu-plot", plotGetter, &cpuSeries, cpuSeries.count, 0, "CPU 帧 (ms)", 0.0f, FLT_MAX,
                     ImVec2(-FLT_MIN, 48.0f));
    ImGui::PlotLines("##gpu-plot", plotGetter, &gpuSeries, gpuSeries.count, 0, "GPU 帧 (ms)", 0.0f, FLT_MAX,
                     ImVec2(-FLT_MIN, 48.0f));

    if (ImGui::BeginTable("passes", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("阶段");
        ImGui::TableSetupColumn("CPU ms");
        ImGui::TableSetupColumn("GPU ms");
        ImGui::TableHeadersRow();
        const bool gpuOk = profiler.gpuTimingAvailable();
        auto row = [](const char* name, float cpuMs, float gpuMs, bool hasGpu) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", cpuMs);
            ImGui::TableNextColumn();
            if (hasGpu)
                ImGui::Text("%.3f", gpuMs);
            else
                ImGui::TextDisabled("-");
        };
        const float mainCpu = profiler.scopeMs(FrameProfiler::CpuOpaquePass)
                              + profiler.scopeMs(FrameProfiler::CpuGroundPass)
                              + profiler.scopeMs(FrameProfiler::CpuTransparentPass)
                              + profiler.scopeMs(FrameProfiler::CpuSkyboxPass);
        row("阴影 pass", profiler.scopeMs(FrameProfiler::CpuShadowPass), profiler.gpuMs(FrameProfiler::GpuShadowPass), gpuOk);
        row("  不透明 pass", profiler.scopeMs(FrameProfiler::CpuOpaquePass), 0.0f, false);
        row("  地面", profiler.scopeMs(FrameProfiler::CpuGroundPass), 0.0f, false);
        row("  透明 pass", profiler.scopeMs(FrameProfiler::CpuTransparentPass), 0.0f, false);
        row("  天空盒", profiler.scopeMs(FrameProfiler::CpuSkyboxPass), 0.0f, false);
        row("主 pass 合计", mainCpu, profiler.gpuMs(FrameProfiler::GpuMainPass), gpuOk);
        row("编辑器叠加层", profiler.scopeMs(FrameProfiler::CpuOverlay), profiler.gpuMs(FrameProfiler::GpuOverlay), gpuOk);
        ImGui::EndTable();
    }
    const SceneFrameStats& stats = m_renderer.frameStats();
    ImGui::Text("主 pass：%d 个节点   %d 次 draw   %lld 三角形", stats.nodesDrawn, stats.drawCalls, stats.triangles);
    ImGui::TextWrapped("GPU 时间戳在命令流里打点，结果延迟几帧非阻塞回读，表里的 GPU 列是最近一次回读的值；"
                       "CPU 只统计 paintGL 内部，不含 Qt 交换缓冲的等待。");
    ImGui::End();
}

void SceneEditor::drawSceneInfo()
{
    if (!m_window.info)
        return;
    const ImGuiIO& io = ImGui::GetIO();
    const float panelWidth = 440.0f;
    ImGui::SetNextWindowPos(ImVec2(qMax(700.0f, io.DisplaySize.x - panelWidth - 12.0f), 338.0f),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelWidth, 258.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("场景信息", &m_window.info)) {
        ImGui::End();
        return;
    }
    if (!m_scene) {
        ImGui::TextWrapped("尚未加载 glTF 场景：左侧文件树点击 .gltf / .glb，或把文件拖进视口。");
        ImGui::End();
        return;
    }
    const gltf::GltfScene& scene = *m_scene;
    const QByteArray name = scene.name().toUtf8();
    const QByteArray path = m_scenePath.toUtf8();
    int primitives = 0;
    for (const gltf::Mesh& mesh : scene.meshes())
        primitives += int(mesh.primitives.size());
    ImGui::TextUnformatted(name.constData());
    ImGui::TextDisabled("%s", path.constData());
    ImGui::Text("节点 %d   网格 %d   图元 %d   材质 %d   贴图 %d", int(scene.nodes().size()),
                int(scene.meshes().size()), primitives, int(scene.materials().size()),
                int(scene.images().size()));
    ImGui::Text("顶点 %d   三角形 %d   加载耗时 %.1f ms", scene.totalVertices(), scene.totalTriangles(), m_loadMs);
    ImGui::Text("%s", m_dirty ? "编辑未保存（Ctrl+S）" : "编辑已保存 / 无改动");
    if (!m_warnings.isEmpty() && ImGui::TreeNode("解析警告")) {
        for (const QString& warning : m_warnings)
            ImGui::BulletText("%s", warning.toUtf8().constData());
        ImGui::TreePop();
    }
    ImGui::End();
}
