// SceneViewport 的 ImGui 编辑器面板与输入转发。
// 拆分自 SceneViewport.cpp：此处只负责 UI 构建与事件桥接，渲染管线见彼处。
#include "SceneViewport.h"

#include <QFileInfo>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "imgui.h"

namespace {

bool toFloat3(const QVector3D& v, float* f) { f[0] = v.x(); f[1] = v.y(); f[2] = v.z(); return false; }
QVector3D fromFloat3(const float* f) { return QVector3D(f[0], f[1], f[2]); }

// 欧拉角（XYZ 序）显示/编辑四元数旋转
QVector3D quatToEuler(const QQuaternion& q)
{
    const float w = q.scalar(), x = q.x(), y = q.y(), z = q.z();
    QVector3D e;
    const float sinp = 2.0f * (w * x + y * z);
    const float cosp = 1.0f - 2.0f * (x * x + y * y);
    e.setX(qRadiansToDegrees(std::atan2(sinp, cosp)));
    const float sinp2 = 2.0f * (w * y - z * x);
    e.setY(qRadiansToDegrees(std::abs(sinp2) >= 1.0f ? std::copysign(90.0f, sinp2) : std::asin(sinp2)));
    const float sinp3 = 2.0f * (w * z + x * y);
    const float cosp3 = 1.0f - 2.0f * (y * y + z * z);
    e.setZ(qRadiansToDegrees(std::atan2(sinp3, cosp3)));
    return e;
}

QQuaternion eulerToQuat(const QVector3D& deg)
{
    return QQuaternion::fromEulerAngles(deg.x(), deg.y(), deg.z());
}

const char* alphaModeName(int m)
{
    switch (m) {
    case 1: return "MASK（裁剪）";
    case 2: return "BLEND（混合）";
    default: return "OPAQUE（不透明）";
    }
}

} // namespace

void SceneViewport::buildEditorUi()
{
    const float margin = 10.0f;
    const float panelW = 372.0f;
    const float top = margin;
    const float availH = static_cast<float>(height()) - margin * 2.0f;

    // ---------- 标题栏 ----------
    ImGui::SetNextWindowPos(ImVec2(margin, top), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, 0), ImGuiCond_FirstUseEver);
    ImGui::Begin("场景编辑器", nullptr, ImGuiWindowFlags_NoCollapse);
    if (ImGui::Button("打开 glTF..."))
        openSceneDialog();
    ImGui::SameLine();
    if (ImGui::Button("演示场景"))
        loadBuiltinDemo();
    ImGui::SameLine();
    if (ImGui::Button("重置相机"))
        resetCamera();
    if (!m_scene.sourcePath.isEmpty())
        ImGui::TextWrapped("文件: %s", QFileInfo(m_scene.sourcePath).fileName().toUtf8().constData());
    else if (!m_scene.displayName.isEmpty())
        ImGui::TextWrapped("%s", m_scene.displayName.toUtf8().constData());
    else
        ImGui::TextUnformatted("未加载场景");
    if (!m_lastError.isEmpty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 170, 80, 255));
        ImGui::TextWrapped("%s", m_lastError.toUtf8().constData());
        ImGui::PopStyleColor();
    }
    ImGui::SeparatorText("场景统计");
    ImGui::Text("节点 %d   图元 %d   材质 %d",
                static_cast<int>(m_scene.nodes.size()),
                static_cast<int>(m_scene.primitives.size()),
                static_cast<int>(m_scene.materials.size()));
    ImGui::Text("顶点 %d   三角形 %d   DrawCall %d",
                m_scene.vertexCount, m_scene.triangleCount, m_lastDraws);
    ImGui::End();

    // ---------- 场景树 ----------
    const float treeY = top + 190.0f;
    const float treeH = availH * 0.42f;
    ImGui::SetNextWindowPos(ImVec2(margin, treeY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, treeH), ImGuiCond_FirstUseEver);
    ImGui::Begin("场景树");
    if (m_scene.nodes.empty()) {
        ImGui::TextUnformatted("（空场景）");
    } else {
        // 可见性沿层级绘制复选框
        struct Entry { int idx; int depth; };
        std::vector<Entry> stack;
        for (auto it = m_scene.roots.rbegin(); it != m_scene.roots.rend(); ++it)
            stack.push_back({*it, 0});
        while (!stack.empty()) {
            const Entry e = stack.back();
            stack.pop_back();
            if (e.idx < 0 || e.idx >= static_cast<int>(m_scene.nodes.size()))
                continue;
            SceneNode& n = m_scene.nodes[e.idx];
            ImGui::PushID(e.idx);
            ImGui::Indent(e.depth * 14.0f);
            bool vis = n.visible;
            if (ImGui::Checkbox("##v", &vis)) {
                n.visible = vis;
                update();
            }
            ImGui::SameLine();
            const bool selected = (m_selectedNode == e.idx);
            const QString label = QStringLiteral("%1  (%2 图元)")
                                      .arg(n.name.isEmpty() ? QStringLiteral("节点 %1").arg(e.idx) : n.name)
                                      .arg(n.primitives.size());
            if (ImGui::Selectable(label.toUtf8().constData(), selected))
                setSelectedNode(e.idx);
            ImGui::Unindent(e.depth * 14.0f);
            ImGui::PopID();
            for (auto it = n.children.rbegin(); it != n.children.rend(); ++it)
                stack.push_back({*it, e.depth + 1});
        }
    }
    ImGui::End();

    // ---------- 属性（选中节点 + 材质） ----------
    const float propY = treeY + treeH + 8.0f;
    ImGui::SetNextWindowPos(ImVec2(margin, propY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, availH - (propY - top)), ImGuiCond_FirstUseEver);
    ImGui::Begin("属性");
    if (m_selectedNode >= 0 && m_selectedNode < static_cast<int>(m_scene.nodes.size())) {
        SceneNode& n = m_scene.nodes[m_selectedNode];
        ImGui::Text("节点: %s", n.name.toUtf8().constData());
        float t[3];
        toFloat3(n.translation, t);
        if (ImGui::DragFloat3("平移", t, 0.05f)) {
            n.translation = fromFloat3(t);
            m_scene.computeBounds();
            update();
        }
        QVector3D euler = quatToEuler(QQuaternion(n.rotation.w(), n.rotation.x(), n.rotation.y(), n.rotation.z()));
        float r[3] = {euler.x(), euler.y(), euler.z()};
        if (ImGui::DragFloat3("旋转 (度)", r, 1.0f)) {
            const QQuaternion q = eulerToQuat(fromFloat3(r));
            n.rotation = QVector4D(q.x(), q.y(), q.z(), q.scalar());
            m_scene.computeBounds();
            update();
        }
        float sc[3];
        toFloat3(n.scale, sc);
        if (ImGui::DragFloat3("缩放", sc, 0.02f, 0.001f, 1000.0f)) {
            n.scale = fromFloat3(sc);
            m_scene.computeBounds();
            update();
        }
        if (ImGui::Button("重置变换")) {
            n.translation = QVector3D(0, 0, 0);
            n.rotation = QVector4D(0, 0, 0, 1);
            n.scale = QVector3D(1, 1, 1);
            m_scene.computeBounds();
            update();
        }
        ImGui::SeparatorText("材质");
        if (!n.primitives.empty()) {
            const int pi = n.primitives.front();
            if (pi >= 0 && pi < static_cast<int>(m_scene.primitives.size()))
                m_selectedMaterial = m_scene.primitives[pi].materialIndex;
        }
        if (m_selectedMaterial >= 0 && m_selectedMaterial < static_cast<int>(m_scene.materials.size())) {
            PbrMaterial& mat = m_scene.materials[m_selectedMaterial];
            ImGui::Text("%s", mat.name.isEmpty() ? QStringLiteral("材质 %1").arg(m_selectedMaterial).toUtf8().constData() : mat.name.toUtf8().constData());
            float bc[3];
            toFloat3(mat.baseColorFactor, bc);
            if (ImGui::ColorEdit3("基础色", bc)) {
                mat.baseColorFactor = fromFloat3(bc);
                update();
            }
            if (ImGui::SliderFloat("金属度", &mat.metallicFactor, 0.0f, 1.0f)) update();
            if (ImGui::SliderFloat("粗糙度", &mat.roughnessFactor, 0.0f, 1.0f)) update();
            float em[3];
            toFloat3(mat.emissiveFactor, em);
            if (ImGui::ColorEdit3("自发光", em)) {
                mat.emissiveFactor = fromFloat3(em);
                update();
            }
            if (mat.normalTex && ImGui::SliderFloat("法线强度", &mat.normalScale, 0.0f, 2.0f)) update();
            if (mat.occlusionTex && ImGui::SliderFloat("遮蔽强度", &mat.occlusionStrength, 0.0f, 1.0f)) update();
            if (mat.alphaMode == 1 && ImGui::SliderFloat("裁剪阈值", &mat.alphaCutoff, 0.0f, 1.0f)) update();
            if (ImGui::Checkbox("双面渲染", &mat.doubleSided)) update();
            ImGui::Text("Alpha: %s", alphaModeName(mat.alphaMode));
            ImGui::TextWrapped("贴图: 基础色%s 金属粗糙%s 法线%s 遮蔽%s 自发光%s",
                               mat.baseColorTex ? "√" : "×",
                               mat.metallicRoughnessTex ? "√" : "×",
                               mat.normalTex ? "√" : "×",
                               mat.occlusionTex ? "√" : "×",
                               mat.emissiveTex ? "√" : "×");
        }
    } else {
        ImGui::TextUnformatted("在场景树中选择一个节点");
    }
    ImGui::End();

    // ---------- 光照 ----------
    // 右列三块面板按可用高度比例堆叠，避免互相遮挡或超出视口
    const float rightX = static_cast<float>(width()) - panelW - margin;
    const float gap = 8.0f;
    const float lightH = qMax(200.0f, availH * 0.44f);
    const float renderH = qMax(160.0f, availH * 0.27f);
    const float perfH = qMax(120.0f, availH - lightH - renderH - gap * 2.0f);
    ImGui::SetNextWindowPos(ImVec2(rightX, top), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, lightH), ImGuiCond_FirstUseEver);
    ImGui::Begin("光照");
    float dir[3];
    toFloat3(m_light.direction, dir);
    if (ImGui::DragFloat3("方向", dir, 0.02f, -1.0f, 1.0f)) {
        m_light.direction = fromFloat3(dir);
        update();
    }
    float lc[3];
    toFloat3(m_light.color, lc);
    if (ImGui::ColorEdit3("颜色", lc)) {
        m_light.color = fromFloat3(lc);
        update();
    }
    if (ImGui::SliderFloat("强度", &m_light.intensity, 0.0f, 20.0f)) update();
    float am[3];
    toFloat3(m_light.ambient, am);
    if (ImGui::ColorEdit3("环境光", am)) {
        m_light.ambient = fromFloat3(am);
        update();
    }
    if (ImGui::SliderFloat("IBL 强度", &m_render.iblIntensity, 0.0f, 3.0f)) update();
    ImGui::SeparatorText("阴影");
    if (ImGui::Checkbox("启用阴影", &m_light.castShadow)) update();
    if (ImGui::SliderFloat("深度偏移", &m_light.shadowBias, 0.0f, 0.01f, "%.4f")) update();
    if (ImGui::SliderFloat("法线偏移", &m_light.shadowNormalBias, 0.0f, 0.2f, "%.3f")) update();
    if (ImGui::Checkbox("自动适配范围", &m_light.autoFit)) update();
    if (!m_light.autoFit) {
        if (ImGui::SliderFloat("正交半宽", &m_light.lightSpan, 0.1f, 500.0f, "%.1f")) update();
        if (ImGui::SliderFloat("光源距离", &m_light.lightDist, 0.5f, 2000.0f, "%.1f")) update();
    }
    const int resOptions[] = {512, 1024, 2048, 4096};
    int resIdx = 2;
    for (int i = 0; i < 4; ++i)
        if (m_light.shadowRes == resOptions[i]) resIdx = i;
    const char* resNames[] = {"512", "1024", "2048", "4096"};
    if (ImGui::Combo("分辨率", &resIdx, resNames, 4)) {
        m_light.shadowRes = resOptions[resIdx];
        recreateShadowTarget();
        update();
    }
    ImGui::End();

    // ---------- 渲染 ----------
    const float renderY = top + lightH + gap;
    ImGui::SetNextWindowPos(ImVec2(rightX, renderY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, renderH), ImGuiCond_FirstUseEver);
    ImGui::Begin("渲染");
    if (ImGui::Checkbox("PBR（关闭为 Phong 对比）", &m_render.pbr)) update();
    if (ImGui::Checkbox("线框", &m_render.wireframe)) update();
    if (ImGui::Checkbox("天空盒", &m_render.skybox)) update();
    if (ImGui::Checkbox("地面网格", &m_render.grid)) update();
    if (ImGui::Checkbox("色调映射 (Reinhard)", &m_render.tonemap)) update();
    if (ImGui::Checkbox("Gamma 校正", &m_render.gamma)) update();
    if (ImGui::SliderFloat("曝光", &m_render.exposure, 0.1f, 4.0f)) update();
    if (ImGui::Checkbox("连续渲染", &m_continuous))
        setContinuousRender(m_continuous);
    if (ImGui::Checkbox("显示编辑器 (H)", &m_uiVisible))
        setUiVisible(m_uiVisible);
    ImGui::SeparatorText("相机");
    if (ImGui::DragFloat("偏航", &m_camYaw, 0.5f)) update();
    if (ImGui::DragFloat("俯仰", &m_camPitch, 0.5f, -89.0f, 89.0f)) update();
    if (ImGui::DragFloat("距离", &m_camDistance, 0.1f, 0.01f, 1e6f, "%.2f")) update();
    float ct[3];
    toFloat3(m_camTarget, ct);
    if (ImGui::DragFloat3("目标点", ct, 0.05f)) {
        m_camTarget = fromFloat3(ct);
        update();
    }
    ImGui::End();

    // ---------- 帧耗时分析 ----------
    const float perfY = renderY + renderH + gap;
    ImGui::SetNextWindowPos(ImVec2(rightX, perfY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, perfH), ImGuiCond_FirstUseEver);
    ImGui::Begin("帧耗时分析");
    double cpuAvg = 0.0, gpuAvg = 0.0, itvAvg = 0.0;
    int gpuN = 0, itvN = 0;
    const int n = static_cast<int>(m_samples.size());
    for (int i = qMax(0, n - 30); i < n; ++i) {
        cpuAvg += m_samples[i].cpuMs;
        if (m_samples[i].gpuMs > 0.0f) { gpuAvg += m_samples[i].gpuMs; ++gpuN; }
    }
    cpuAvg /= qMax(1, qMin(30, n));
    gpuAvg = gpuN ? gpuAvg / gpuN : 0.0;
    for (float v : m_intervals) { if (v > 0.0f) { itvAvg += v; ++itvN; } }
    itvAvg = itvN ? itvAvg / itvN : 0.0;
    const double fps = itvAvg > 0.0 ? 1000.0 / itvAvg : 0.0;
    ImGui::Text("FPS %.1f   帧间隔 %.2f ms", fps, itvAvg);
    ImGui::Text("CPU 绘制 %.2f ms   GPU %.2f ms%s", cpuAvg, gpuAvg, gpuN ? "" : "（无计时）");
    if (!m_samples.empty()) {
        const FrameSample& last = m_samples.back();
        ImGui::Text("分 pass CPU: 阴影 %.2f / 场景 %.2f / UI %.2f ms", last.shadowMs, last.sceneMs, last.uiMs);
        ImGui::Text("DrawCall %d   三角形 %d", last.draws, last.triangles);
    }
    // 滚动历史曲线
    static std::vector<float> cpuHist, gpuHist;
    cpuHist.clear();
    gpuHist.clear();
    for (const FrameSample& s : m_samples) {
        cpuHist.push_back(s.cpuMs);
        gpuHist.push_back(s.gpuMs);
    }
    if (!cpuHist.empty()) {
        float maxMs = 1.0f;
        for (float v : cpuHist) maxMs = qMax(maxMs, v);
        for (float v : gpuHist) maxMs = qMax(maxMs, v);
        char overlay[64];
        snprintf(overlay, sizeof(overlay), "CPU %.2f ms", cpuHist.back());
        ImGui::PlotLines("##cpu", cpuHist.data(), static_cast<int>(cpuHist.size()), 0, overlay, 0.0f, maxMs * 1.2f, ImVec2(-1, 60));
        snprintf(overlay, sizeof(overlay), "GPU %.2f ms", gpuHist.back());
        ImGui::PlotLines("##gpu", gpuHist.data(), static_cast<int>(gpuHist.size()), 0, overlay, 0.0f, maxMs * 1.2f, ImVec2(-1, 60));
    }
    if (ImGui::Button("清空统计")) {
        m_samples.clear();
        m_intervals.clear();
    }
    ImGui::End();
}

// ---------------- ImGui 输入转发 ----------------
// QOpenGLWidget 的事件以逻辑像素计，ImGui IO 亦用逻辑像素，DPR 由 DisplayFramebufferScale 处理。

void SceneViewport::feedImGuiMouse(QMouseEvent* event)
{
    if (!ImGui::GetCurrentContext())
        return;
    ImGuiIO& io = ImGui::GetIO();
    const QPointF p = event->position();
    io.AddMousePosEvent(static_cast<float>(p.x()), static_cast<float>(p.y()));
    const Qt::MouseButtons buttons = event->buttons();
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease) {
        int idx = -1;
        switch (event->button()) {
        case Qt::LeftButton:   idx = ImGuiMouseButton_Left; break;
        case Qt::RightButton:  idx = ImGuiMouseButton_Right; break;
        case Qt::MiddleButton: idx = ImGuiMouseButton_Middle; break;
        default: break;
        }
        if (idx >= 0)
            io.AddMouseButtonEvent(idx, event->type() == QEvent::MouseButtonPress);
    }
    Q_UNUSED(buttons);
}

void SceneViewport::feedImGuiWheel(QWheelEvent* event)
{
    if (!ImGui::GetCurrentContext())
        return;
    ImGuiIO& io = ImGui::GetIO();
    const QPoint delta = event->angleDelta();
    io.AddMouseWheelEvent(static_cast<float>(delta.x()) / 120.0f, static_cast<float>(delta.y()) / 120.0f);
}

void SceneViewport::feedImGuiKey(QKeyEvent* event)
{
    if (!ImGui::GetCurrentContext())
        return;
    ImGuiIO& io = ImGui::GetIO();
    const bool down = event->type() == QEvent::KeyPress;
    io.AddKeyEvent(ImGuiMod_Ctrl, (event->modifiers() & Qt::ControlModifier) != 0);
    io.AddKeyEvent(ImGuiMod_Shift, (event->modifiers() & Qt::ShiftModifier) != 0);
    io.AddKeyEvent(ImGuiMod_Alt, (event->modifiers() & Qt::AltModifier) != 0);
    io.AddKeyEvent(ImGuiMod_Super, (event->modifiers() & Qt::MetaModifier) != 0);

    ImGuiKey key = ImGuiKey_None;
    switch (event->key()) {
    case Qt::Key_Tab:       key = ImGuiKey_Tab; break;
    case Qt::Key_Left:      key = ImGuiKey_LeftArrow; break;
    case Qt::Key_Right:     key = ImGuiKey_RightArrow; break;
    case Qt::Key_Up:        key = ImGuiKey_UpArrow; break;
    case Qt::Key_Down:      key = ImGuiKey_DownArrow; break;
    case Qt::Key_PageUp:    key = ImGuiKey_PageUp; break;
    case Qt::Key_PageDown:  key = ImGuiKey_PageDown; break;
    case Qt::Key_Home:      key = ImGuiKey_Home; break;
    case Qt::Key_End:       key = ImGuiKey_End; break;
    case Qt::Key_Insert:    key = ImGuiKey_Insert; break;
    case Qt::Key_Delete:    key = ImGuiKey_Delete; break;
    case Qt::Key_Backspace: key = ImGuiKey_Backspace; break;
    case Qt::Key_Space:     key = ImGuiKey_Space; break;
    case Qt::Key_Return:
    case Qt::Key_Enter:     key = ImGuiKey_Enter; break;
    case Qt::Key_Escape:    key = ImGuiKey_Escape; break;
    default: break;
    }
    if (key != ImGuiKey_None)
        io.AddKeyEvent(key, down);

    // 可打印字符（含中文输入法上屏）走文本输入
    if (down && !event->text().isEmpty()) {
        const QString text = event->text();
        for (const QChar& c : text) {
            const char16_t u = c.unicode();
            if (u >= 0x20 && u != 0x7F)
                io.AddInputCharacter(static_cast<unsigned int>(u));
        }
    }
}

void SceneViewport::requestOpenSceneDialog()
{
    openSceneDialog();
}