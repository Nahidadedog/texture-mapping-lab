#pragma once

#include <QElapsedTimer>

#include <array>

#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;

// 帧耗时分析器：CPU 作用域计时 + GPU 时间戳查询，全程不阻塞渲染线程。
//
// CPU：beginFrame/endFrame 包住整个 paintGL，beginScope/endScope 包住各渲染阶段，
//      用 QElapsedTimer 直接测量。
// GPU：glQueryCounter(GL_TIMESTAMP) 在命令流里打点。结果要等 GPU 真正执行到那里才可读，
//      所以每个阶段用 kGpuSlots 个查询对象轮转：开始新测量前先"非阻塞地"看看上一轮的
//      结果有没有出来；超过若干帧还没出来才阻塞等待一次。绝不在当前帧内等当前帧的结果。
//
// 历史：保留最近 kHistory 帧的 CPU / GPU 帧耗时，供编辑器画曲线并统计均值 / P95 / 最大值。
class VIEWER_CORE_EXPORT FrameProfiler
{
public:
    enum CpuScope {
        CpuShadowPass,
        CpuOpaquePass,
        CpuGroundPass,       // 接收阴影的地面
        CpuTransparentPass,
        CpuSkyboxPass,
        CpuOverlay,          // ImGui 等叠加层
        CpuScopeCount
    };
    enum GpuTimer {
        GpuShadowPass,
        GpuMainPass,
        GpuOverlay,
        GpuTimerCount
    };
    static constexpr int kHistory = 240;
    static constexpr int kGpuSlots = 4;

    struct Stats {
        float avg = 0.0f;
        float min = 0.0f;
        float max = 0.0f;
        float p95 = 0.0f;
    };

    // RAII：构造 / 析构自动包住一个 CPU 作用域
    class ScopedCpu
    {
    public:
        ScopedCpu(FrameProfiler& profiler, CpuScope scope);
        ~ScopedCpu();
        ScopedCpu(const ScopedCpu&) = delete;
        ScopedCpu& operator=(const ScopedCpu&) = delete;

    private:
        FrameProfiler& m_profiler;
        CpuScope m_scope;
    };

    void beginFrame(QOpenGLFunctions_3_3_Core* gl);
    void endFrame();

    void beginScope(CpuScope scope);
    void endScope(CpuScope scope);
    float scopeMs(CpuScope scope) const { return m_scopeMs[scope]; }

    void beginGpu(QOpenGLFunctions_3_3_Core* gl, GpuTimer timer);
    void endGpu(QOpenGLFunctions_3_3_Core* gl, GpuTimer timer);
    float gpuMs(GpuTimer timer) const { return m_lastGpu[timer]; }
    bool gpuTimingAvailable() const { return m_gpuAvailable; }
    void destroy(QOpenGLFunctions_3_3_Core* gl);

    // 历史数据（环形缓冲，historySize() 条，旧 -> 新由 historyOffset() 对应）
    int historySize() const { return m_histCount; }
    int historyOffset() const { return m_histHead; }   // 最新一帧之后的位置 = 最旧一帧
    const float* cpuHistory() const { return m_cpuHist.data(); }
    const float* gpuHistory() const { return m_gpuHist.data(); }

    float lastCpuFrameMs() const { return m_lastCpuFrame; }
    float lastGpuFrameMs() const;
    Stats cpuStats() const;
    Stats gpuStats() const;

    static const char* scopeName(CpuScope scope);
    static const char* gpuTimerName(GpuTimer timer);

private:
    struct GpuSlot {
        unsigned int beginQuery = 0;
        unsigned int endQuery = 0;
        bool pending = false;
        long long issuedFrame = -1;
    };

    bool pollGpu(QOpenGLFunctions_3_3_Core* gl, GpuTimer timer, GpuSlot& slot, bool block);
    Stats computeStats(const float* values) const;

    bool m_inFrame = false;
    QElapsedTimer m_frameTimer;
    std::array<QElapsedTimer, CpuScopeCount> m_scopeTimers{};
    std::array<float, CpuScopeCount> m_scopeMs{};

    std::array<std::array<GpuSlot, kGpuSlots>, GpuTimerCount> m_slots{};
    std::array<int, GpuTimerCount> m_nextSlot{};
    std::array<GpuSlot*, GpuTimerCount> m_activeSlot{};
    std::array<float, GpuTimerCount> m_lastGpu{};
    bool m_gpuAvailable = true;

    std::array<float, kHistory> m_cpuHist{};
    std::array<float, kHistory> m_gpuHist{};
    int m_histCount = 0;
    int m_histHead = 0;
    long long m_frameIndex = 0;
    float m_lastCpuFrame = 0.0f;
};
