#include "ImGuiLayer.h"

#include <cfloat>
#include <vector>

#include <QFile>
#include <Qt>

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"

namespace {

// 中文界面需要 CJK 字体；按平台常见路径依次尝试，找不到时退回 ImGui 默认字体
const char* const kFontCandidates[] = {
    "C:/Windows/Fonts/msyh.ttc",
    "C:/Windows/Fonts/msyh.ttf",
    "C:/Windows/Fonts/simhei.ttf",
    "C:/Windows/Fonts/simsun.ttc",
    "C:/Windows/Fonts/Deng.ttf",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
    "/System/Library/Fonts/PingFang.ttc",
};

ImGuiKey mapKey(int qtKey)
{
    if (qtKey >= Qt::Key_A && qtKey <= Qt::Key_Z)
        return static_cast<ImGuiKey>(ImGuiKey_A + (qtKey - Qt::Key_A));
    if (qtKey >= Qt::Key_0 && qtKey <= Qt::Key_9)
        return static_cast<ImGuiKey>(ImGuiKey_0 + (qtKey - Qt::Key_0));
    if (qtKey >= Qt::Key_F1 && qtKey <= Qt::Key_F12)
        return static_cast<ImGuiKey>(ImGuiKey_F1 + (qtKey - Qt::Key_F1));
    switch (qtKey) {
    case Qt::Key_Tab: return ImGuiKey_Tab;
    case Qt::Key_Left: return ImGuiKey_LeftArrow;
    case Qt::Key_Right: return ImGuiKey_RightArrow;
    case Qt::Key_Up: return ImGuiKey_UpArrow;
    case Qt::Key_Down: return ImGuiKey_DownArrow;
    case Qt::Key_PageUp: return ImGuiKey_PageUp;
    case Qt::Key_PageDown: return ImGuiKey_PageDown;
    case Qt::Key_Home: return ImGuiKey_Home;
    case Qt::Key_End: return ImGuiKey_End;
    case Qt::Key_Insert: return ImGuiKey_Insert;
    case Qt::Key_Delete: return ImGuiKey_Delete;
    case Qt::Key_Backspace: return ImGuiKey_Backspace;
    case Qt::Key_Space: return ImGuiKey_Space;
    case Qt::Key_Enter:
    case Qt::Key_Return: return ImGuiKey_Enter;
    case Qt::Key_Escape: return ImGuiKey_Escape;
    case Qt::Key_Control: return ImGuiKey_LeftCtrl;
    case Qt::Key_Shift: return ImGuiKey_LeftShift;
    case Qt::Key_Alt: return ImGuiKey_LeftAlt;
    case Qt::Key_Meta: return ImGuiKey_LeftSuper;
    case Qt::Key_Minus: return ImGuiKey_Minus;
    case Qt::Key_Equal: return ImGuiKey_Equal;
    case Qt::Key_BracketLeft: return ImGuiKey_LeftBracket;
    case Qt::Key_BracketRight: return ImGuiKey_RightBracket;
    case Qt::Key_Backslash: return ImGuiKey_Backslash;
    case Qt::Key_Semicolon: return ImGuiKey_Semicolon;
    case Qt::Key_Apostrophe: return ImGuiKey_Apostrophe;
    case Qt::Key_Comma: return ImGuiKey_Comma;
    case Qt::Key_Period: return ImGuiKey_Period;
    case Qt::Key_Slash: return ImGuiKey_Slash;
    case Qt::Key_QuoteLeft: return ImGuiKey_GraveAccent;
    default: return ImGuiKey_None;
    }
}

ImGuiMouseButton mapMouseButton(int qtButton)
{
    switch (qtButton) {
    case Qt::LeftButton: return ImGuiMouseButton_Left;
    case Qt::RightButton: return ImGuiMouseButton_Right;
    case Qt::MiddleButton: return ImGuiMouseButton_Middle;
    default: return ImGuiMouseButton_Left;
    }
}

} // namespace

ImGuiLayer::ImGuiLayer() = default;

ImGuiLayer::~ImGuiLayer() = default;

bool ImGuiLayer::initialize(float devicePixelRatio)
{
    if (m_initialized)
        return true;
    m_dpr = devicePixelRatio > 0.5f ? devicePixelRatio : 1.0f;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // 不写 imgui.ini，布局由编辑器固定
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.ScrollbarRounding = 6.0f;
    style.WindowPadding = ImVec2(10.0f, 10.0f);
    style.FramePadding = ImVec2(7.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.082f, 0.098f, 0.94f);
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.10f, 0.11f, 0.13f, 1.0f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.19f, 0.24f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.22f, 0.42f, 0.62f, 0.55f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.28f, 0.52f, 0.76f, 0.75f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.20f, 0.32f, 0.44f, 0.85f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.44f, 0.62f, 1.0f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.40f, 0.65f, 0.90f, 0.9f);

    const float fontSize = 16.0f * m_dpr;
    bool fontLoaded = false;
    // 常用字表之外，界面里还有少量生僻字（渲 / 辑 / 曝 / 帧 / 糙 / 蔽 / 拽 / 滚），单独追加
    static std::vector<ImWchar> glyphRanges;
    if (glyphRanges.empty()) {
        const ImWchar* common = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
        for (const ImWchar* p = common; *p; p += 2) {
            glyphRanges.push_back(p[0]);
            glyphRanges.push_back(p[1]);
        }
        const ImWchar extras[] = {0x6E32, 0x8F91, 0x66DD, 0x5E27, 0x7CD9, 0x853D, 0x62FD, 0x6EDA};
        for (ImWchar ch : extras) {
            glyphRanges.push_back(ch);
            glyphRanges.push_back(ch);
        }
        glyphRanges.push_back(0);
    }
    for (const char* path : kFontCandidates) {
        if (!QFile::exists(QString::fromUtf8(path)))
            continue;
        ImFontConfig config;
        config.OversampleH = 2;
        config.OversampleV = 2;
        config.PixelSnapH = false;
        if (io.Fonts->AddFontFromFileTTF(path, fontSize, &config, glyphRanges.data())) {
            io.FontGlobalScale = 1.0f / m_dpr;
            fontLoaded = true;
            break;
        }
    }
    if (!fontLoaded) {
        io.Fonts->AddFontDefault();
        io.FontGlobalScale = 1.0f;
    }

    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) {
        ImGui::DestroyContext();
        return false;
    }
    m_initialized = true;
    return true;
}

void ImGuiLayer::shutdown()
{
    if (!m_initialized)
        return;
    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    m_initialized = false;
}

void ImGuiLayer::beginFrame(int logicalWidth, int logicalHeight, float devicePixelRatio, float deltaSeconds)
{
    if (!m_initialized)
        return;
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(logicalWidth), static_cast<float>(logicalHeight));
    io.DisplayFramebufferScale = ImVec2(devicePixelRatio, devicePixelRatio);
    io.DeltaTime = deltaSeconds > 0.0001f ? deltaSeconds : 1.0f / 60.0f;
    io.MouseDrawCursor = io.WantCaptureMouse; // 在 ImGui 窗口上使用软件光标
    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();
}

void ImGuiLayer::endFrame()
{
    if (!m_initialized)
        return;
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void ImGuiLayer::onMouseMove(float x, float y)
{
    if (m_initialized)
        ImGui::GetIO().AddMousePosEvent(x, y);
}

void ImGuiLayer::onMouseButton(int qtButton, bool down, float x, float y)
{
    if (!m_initialized)
        return;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(mapMouseButton(qtButton), down);
}

void ImGuiLayer::onWheel(float deltaX, float deltaY, float x, float y)
{
    if (!m_initialized)
        return;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    io.AddMouseWheelEvent(deltaX, deltaY);
}

void ImGuiLayer::onKey(int qtKey, bool down)
{
    if (!m_initialized)
        return;
    const ImGuiKey key = mapKey(qtKey);
    if (key != ImGuiKey_None)
        ImGui::GetIO().AddKeyEvent(key, down);
}

void ImGuiLayer::onText(const QString& text)
{
    if (!m_initialized || text.isEmpty())
        return;
    ImGui::GetIO().AddInputCharactersUTF8(text.toUtf8().constData());
}

void ImGuiLayer::onFocus(bool focused)
{
    if (m_initialized)
        ImGui::GetIO().AddFocusEvent(focused);
}

void ImGuiLayer::onMouseLeave()
{
    if (m_initialized)
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
}

bool ImGuiLayer::wantsMouse() const
{
    return m_initialized && ImGui::GetIO().WantCaptureMouse;
}

bool ImGuiLayer::wantsKeyboard() const
{
    return m_initialized && ImGui::GetIO().WantCaptureKeyboard;
}
