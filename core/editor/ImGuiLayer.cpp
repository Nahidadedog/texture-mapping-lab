#include "ImGuiLayer.h"

#include <QDebug>
#include <QEvent>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>

#include <cfloat>

#include "FrameProfiler.h"
#include "GLViewport.h"
#include "SceneRenderer.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"

namespace {

constexpr const char* kGlslVersion = "#version 330 core";

// Qt 键码 -> ImGui 键。只映射导航 / 编辑 / 快捷键会用到的键；
// 文本内容本身由 QKeyEvent::text() 与输入法提交事件直接送入 ImGui。
ImGuiKey imguiKeyForQt(int key)
{
    switch (key) {
    case Qt::Key_Tab: return ImGuiKey_Tab;
    case Qt::Key_Left: return ImGuiKey_LeftArrow;
    case Qt::Key_Right: return ImGuiKey_RightArrow;
    case Qt::Key_Up: return ImGuiKey_UpArrow;
    case Qt::Key_Down: return ImGuiKey_DownArrow;
    case Qt::Key_Home: return ImGuiKey_Home;
    case Qt::Key_End: return ImGuiKey_End;
    case Qt::Key_PageUp: return ImGuiKey_PageUp;
    case Qt::Key_PageDown: return ImGuiKey_PageDown;
    case Qt::Key_Backspace: return ImGuiKey_Backspace;
    case Qt::Key_Delete: return ImGuiKey_Delete;
    case Qt::Key_Return:
    case Qt::Key_Enter: return ImGuiKey_Enter;
    case Qt::Key_Escape: return ImGuiKey_Escape;
    case Qt::Key_Space: return ImGuiKey_Space;
    case Qt::Key_Insert: return ImGuiKey_Insert;
    default: break;
    }
    // 字母 / 数字在 ImGui 里是连续编号的
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return ImGuiKey(ImGuiKey_A + (key - Qt::Key_A));
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return ImGuiKey(ImGuiKey_0 + (key - Qt::Key_0));
    if (key >= Qt::Key_F1 && key <= Qt::Key_F10)
        return ImGuiKey(ImGuiKey_F1 + (key - Qt::Key_F1));
    return ImGuiKey_None;
}

void forwardModifiers(Qt::KeyboardModifiers modifiers)
{
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_ModCtrl, modifiers.testFlag(Qt::ControlModifier));
    io.AddKeyEvent(ImGuiKey_ModShift, modifiers.testFlag(Qt::ShiftModifier));
    io.AddKeyEvent(ImGuiKey_ModAlt, modifiers.testFlag(Qt::AltModifier));
    io.AddKeyEvent(ImGuiKey_ModSuper, modifiers.testFlag(Qt::MetaModifier));
}

int imguiMouseButton(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton: return 0;
    case Qt::RightButton: return 1;
    case Qt::MiddleButton: return 2;
    default: return -1;
    }
}

// 加载带中文字形的系统字体；ImGui 自带的 ProggyClean 只有 ASCII，中文会显示成 "?"
void loadUiFont(float sizePixels)
{
    ImGuiIO& io = ImGui::GetIO();
    // 常用 2500 字范围不含"渲 / 帧 / 糙"这类字，而 glTF 的节点 / 材质名也可能有任意汉字，
    // 所以直接用完整简体汉字范围；关闭水平过采样抵消掉字形的数量带来的光栅化开销
    const ImWchar* ranges = io.Fonts->GetGlyphRangesChineseFull();
    static const char* candidates[] = {
        "C:/Windows/Fonts/msyh.ttc",      // 微软雅黑
        "C:/Windows/Fonts/msyhbd.ttc",
        "C:/Windows/Fonts/simhei.ttf",    // 黑体
        "C:/Windows/Fonts/Deng.ttf",      // 等线
        "C:/Windows/Fonts/simsun.ttc",    // 宋体
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/System/Library/Fonts/PingFang.ttc",
    };
    for (const char* path : candidates) {
        if (!QFileInfo::exists(QString::fromUtf8(path)))
            continue;
        ImFontConfig config;
        config.OversampleH = 1;
        config.PixelSnapH = true;
        if (io.Fonts->AddFontFromFileTTF(path, sizePixels, &config, ranges))
            return;
    }
    io.Fonts->AddFontDefault();   // 没有中文字体：退回默认字体（界面仍可用，中文显示不全）
}

} // namespace

// 不设 QObject 父对象：所有权归 MainWindow 的 unique_ptr，避免"父对象删除 + 智能指针删除"双重释放。
// 析构顺序由 MainWindow 的成员声明顺序保证：先于视口销毁。
ImGuiLayer::ImGuiLayer(GLViewport* viewport) : QObject(), m_viewport(viewport)
{
    m_viewport->installEventFilter(this);
    // 让输入法（中文 IME）把提交字符串送到视口
    m_viewport->setAttribute(Qt::WA_InputMethodEnabled, true);
    connect(m_viewport, &GLViewport::glInitialized, this, &ImGuiLayer::onGlInitialized);
    connect(m_viewport, &GLViewport::overlayPaint, this, &ImGuiLayer::onOverlayPaint);
    connect(m_viewport, &GLViewport::glAboutToDestroy, this, &ImGuiLayer::onGlAboutToDestroy);
}

ImGuiLayer::~ImGuiLayer()
{
    // 视口析构时会先发 glAboutToDestroy；但本对象是 MainWindow 的成员，通常先于视口析构，
    // 所以这里兜底：ImGui 的 GL 后端要删着色器 / 字体纹理，必须让视口的上下文 current
    if (m_initialized && m_viewport) {
        m_viewport->makeCurrent();
        onGlAboutToDestroy();
        m_viewport->doneCurrent();
    }
    if (m_viewport)
        m_viewport->removeEventFilter(this);
}

void ImGuiLayer::setEnabled(bool enabled)
{
    m_enabled = enabled;
    if (m_viewport)
        m_viewport->update();
}

bool ImGuiLayer::wantsTextInput() const
{
    return m_initialized && ImGui::GetIO().WantTextInput;
}

void ImGuiLayer::onGlInitialized()
{
    if (m_initialized)
        return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // 不往工作目录里写 imgui.ini
    loadUiFont(18.0f * float(m_viewport->devicePixelRatioF()));

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.ScrollbarRounding = 6.0f;
    style.WindowPadding = ImVec2(10.0f, 8.0f);
    style.ItemSpacing = ImVec2(8.0f, 5.0f);

    if (!ImGui_ImplOpenGL3_Init(kGlslVersion)) {
        qWarning() << "ImGui: OpenGL3 后端初始化失败，编辑器界面不可用";
        return;
    }
    m_initialized = true;
    m_clock.start();
}

void ImGuiLayer::onOverlayPaint()
{
    if (!m_initialized || !m_enabled)
        return;
    QOpenGLFunctions_3_3_Core* gl = m_viewport->functions();
    ImGuiIO& io = ImGui::GetIO();
    // ImGui 内部用像素坐标；Qt 给的是设备无关像素，这里直接用帧缓冲尺寸
    io.DisplaySize = ImVec2(float(m_viewport->framebufferWidth()), float(m_viewport->framebufferHeight()));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    io.DeltaTime = m_clock.isValid() ? qMax(1e-4f, float(m_clock.restart()) / 1000.0f) : 1.0f / 60.0f;

    FrameProfiler& profiler = m_viewport->sceneRenderer().profiler();
    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();
    if (m_draw)
        m_draw();
    ImGui::Render();

    profiler.beginGpu(gl, FrameProfiler::GpuOverlay);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    profiler.endGpu(gl, FrameProfiler::GpuOverlay);

    if (m_postDraw)
        m_postDraw();

    // 编辑器里有实时曲线 / 悬停高亮，需要连续刷新
    m_viewport->update();
}

void ImGuiLayer::onGlAboutToDestroy()
{
    if (!m_initialized)
        return;
    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    m_initialized = false;
}

void ImGuiLayer::forwardMouseButton(QMouseEvent* event, bool pressed)
{
    ImGuiIO& io = ImGui::GetIO();
    const float dpr = float(m_viewport->devicePixelRatioF());
    io.AddMousePosEvent(float(event->position().x()) * dpr, float(event->position().y()) * dpr);
    const int button = imguiMouseButton(event->button());
    if (button >= 0)
        io.AddMouseButtonEvent(button, pressed);
}

void ImGuiLayer::forwardKey(QKeyEvent* event, bool pressed)
{
    ImGuiIO& io = ImGui::GetIO();
    forwardModifiers(event->modifiers());
    const ImGuiKey key = imguiKeyForQt(event->key());
    if (key != ImGuiKey_None)
        io.AddKeyEvent(key, pressed);
    // 可打印字符：交给 ImGui 的输入框（Ctrl 组合键不是文本输入）
    if (pressed && !(event->modifiers() & Qt::ControlModifier) && !event->text().isEmpty())
        io.AddInputCharactersUTF8(event->text().toUtf8().constData());
}

bool ImGuiLayer::eventFilter(QObject* watched, QEvent* event)
{
    if (!m_initialized || !m_enabled || watched != m_viewport)
        return QObject::eventFilter(watched, event);
    ImGuiIO& io = ImGui::GetIO();

    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        forwardMouseButton(static_cast<QMouseEvent*>(event), true);
        m_pressInOverlay = io.WantCaptureMouse;
        if (m_pressInOverlay) {
            // 点在编辑器窗口上：让视口拿到键盘焦点，后续按键才会送到这里
            m_viewport->setFocus(Qt::MouseFocusReason);
            return true;
        }
        return false;
    case QEvent::MouseButtonRelease:
        forwardMouseButton(static_cast<QMouseEvent*>(event), false);
        // 拖拽从编辑器窗口内开始、在窗口外松开：不能让相机收到"没有按下过的释放"
        if (m_pressInOverlay) {
            m_pressInOverlay = false;
            return true;
        }
        return io.WantCaptureMouse;
    case QEvent::MouseMove: {
        const QMouseEvent* mouse = static_cast<QMouseEvent*>(event);
        const float dpr = float(m_viewport->devicePixelRatioF());
        io.AddMousePosEvent(float(mouse->position().x()) * dpr, float(mouse->position().y()) * dpr);
        return io.WantCaptureMouse || m_pressInOverlay;
    }
    case QEvent::Wheel: {
        QWheelEvent* wheel = static_cast<QWheelEvent*>(event);
        io.AddMousePosEvent(float(wheel->position().x()) * float(m_viewport->devicePixelRatioF()),
                            float(wheel->position().y()) * float(m_viewport->devicePixelRatioF()));
        io.AddMouseWheelEvent(wheel->angleDelta().x() / 120.0f, wheel->angleDelta().y() / 120.0f);
        return io.WantCaptureMouse;
    }
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
        forwardKey(static_cast<QKeyEvent*>(event), event->type() == QEvent::KeyPress);
        return io.WantCaptureKeyboard || io.WantTextInput;
    case QEvent::ShortcutOverride:
        // 正在输入文字时，不让 Qt 快捷键（如 F2）抢走按键
        if (io.WantTextInput) {
            event->accept();
            return true;
        }
        return false;
    case QEvent::InputMethod: {
        auto* ime = static_cast<QInputMethodEvent*>(event);
        if (!ime->commitString().isEmpty())
            io.AddInputCharactersUTF8(ime->commitString().toUtf8().constData());
        return io.WantTextInput;
    }
    case QEvent::Leave:
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        return false;
    default:
        return QObject::eventFilter(watched, event);
    }
}
