#include "FrameProfiler.h"

#include <QOpenGLFunctions_3_3_Core>

#include <algorithm>

FrameProfiler::ScopedCpu::ScopedCpu(FrameProfiler& profiler, CpuScope scope)
    : m_profiler(profiler), m_scope(scope)
{
    m_profiler.beginScope(scope);
}

FrameProfiler::ScopedCpu::~ScopedCpu()
{
    m_profiler.endScope(m_scope);
}

const char* FrameProfiler::scopeName(CpuScope scope)
{
    switch (scope) {
    case CpuShadowPass: return "阴影 pass";
    case CpuOpaquePass: return "不透明 pass";
    case CpuGroundPass: return "地面";
    case CpuTransparentPass: return "透明 pass";
    case CpuSkyboxPass: return "天空盒";
    case CpuOverlay: return "编辑器叠加层";
    default: return "?";
    }
}

const char* FrameProfiler::gpuTimerName(GpuTimer timer)
{
    switch (timer) {
    case GpuShadowPass: return "阴影 pass";
    case GpuMainPass: return "主 pass";
    case GpuOverlay: return "编辑器叠加层";
    default: return "?";
    }
}

void FrameProfiler::beginFrame(QOpenGLFunctions_3_3_Core* gl)
{
    m_inFrame = true;
    if (!gl)
        return;
    // 先把之前几轮的 GPU 查询结果收回来（几乎总是非阻塞）。
    // 落后超过 2 轮轮转还没出结果的，说明 GPU 严重滞后，阻塞读一次避免永远读不到。
    for (int t = 0; t < GpuTimerCount; ++t) {
        for (GpuSlot& slot : m_slots[size_t(t)]) {
            if (!slot.pending)
                continue;
            const bool stale = m_frameIndex - slot.issuedFrame > 2 * kGpuSlots;
            pollGpu(gl, GpuTimer(t), slot, stale);
        }
    }
    m_frameTimer.start();
}

void FrameProfiler::endFrame()
{
    if (!m_inFrame)
        return;
    m_inFrame = false;
    m_lastCpuFrame = float(m_frameTimer.nsecsElapsed()) / 1e6f;
    m_cpuHist[size_t(m_histHead)] = m_lastCpuFrame;
    m_gpuHist[size_t(m_histHead)] = lastGpuFrameMs();
    m_histHead = (m_histHead + 1) % kHistory;
    m_histCount = qMin(m_histCount + 1, kHistory);
    ++m_frameIndex;
}

void FrameProfiler::beginScope(CpuScope scope)
{
    m_scopeTimers[scope].start();
}

void FrameProfiler::endScope(CpuScope scope)
{
    m_scopeMs[scope] = float(m_scopeTimers[scope].nsecsElapsed()) / 1e6f;
}

void FrameProfiler::beginGpu(QOpenGLFunctions_3_3_Core* gl, GpuTimer timer)
{
    if (!gl || !m_gpuAvailable)
        return;
    // 注意：变量不能叫 slots——Qt 把 slots 定义成了空宏
    std::array<GpuSlot, kGpuSlots>& timerSlots = m_slots[timer];
    GpuSlot& slot = timerSlots[size_t(m_nextSlot[timer])];
    if (slot.pending) {
        // 先回收上一轮的查询对象；还没出结果就等一下（它已经是几帧前的了）
        pollGpu(gl, timer, slot, true);
    }
    if (!slot.beginQuery)
        gl->glGenQueries(1, &slot.beginQuery);
    if (!slot.endQuery)
        gl->glGenQueries(1, &slot.endQuery);
    if (!slot.beginQuery || !slot.endQuery) {
        m_gpuAvailable = false;
        return;
    }
    gl->glQueryCounter(slot.beginQuery, GL_TIMESTAMP);
    slot.pending = true;
    slot.issuedFrame = m_frameIndex;
    m_activeSlot[timer] = &slot;
    m_nextSlot[timer] = (m_nextSlot[timer] + 1) % kGpuSlots;
}

void FrameProfiler::endGpu(QOpenGLFunctions_3_3_Core* gl, GpuTimer timer)
{
    GpuSlot* slot = m_activeSlot[timer];
    if (!gl || !slot)
        return;
    gl->glQueryCounter(slot->endQuery, GL_TIMESTAMP);
    m_activeSlot[timer] = nullptr;
}

bool FrameProfiler::pollGpu(QOpenGLFunctions_3_3_Core* gl, GpuTimer timer, GpuSlot& slot, bool block)
{
    if (!gl)
        return false;
    if (!block) {
        GLint available = 0;
        gl->glGetQueryObjectiv(slot.endQuery, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            return false;
    }
    GLuint64 beginStamp = 0;
    GLuint64 endStamp = 0;
    gl->glGetQueryObjectui64v(slot.beginQuery, GL_QUERY_RESULT, &beginStamp);
    gl->glGetQueryObjectui64v(slot.endQuery, GL_QUERY_RESULT, &endStamp);
    m_lastGpu[timer] = float(double(endStamp - beginStamp) / 1e6);
    slot.pending = false;
    return true;
}

float FrameProfiler::lastGpuFrameMs() const
{
    if (!m_gpuAvailable)
        return 0.0f;
    float total = 0.0f;
    for (float v : m_lastGpu)
        total += v;
    return total;
}

void FrameProfiler::destroy(QOpenGLFunctions_3_3_Core* gl)
{
    if (!gl)
        return;
    for (auto& timerSlots : m_slots) {
        for (GpuSlot& slot : timerSlots) {
            if (slot.beginQuery)
                gl->glDeleteQueries(1, &slot.beginQuery);
            if (slot.endQuery)
                gl->glDeleteQueries(1, &slot.endQuery);
            slot = GpuSlot();
        }
    }
    m_activeSlot.fill(nullptr);
    m_nextSlot.fill(0);
}

FrameProfiler::Stats FrameProfiler::computeStats(const float* values) const
{
    Stats stats;
    if (m_histCount == 0)
        return stats;
    float sum = 0.0f;
    stats.min = 1e30f;
    stats.max = 0.0f;
    for (int i = 0; i < m_histCount; ++i) {
        const float v = values[size_t(i)];
        sum += v;
        stats.min = qMin(stats.min, v);
        stats.max = qMax(stats.max, v);
    }
    stats.avg = sum / float(m_histCount);
    // P95：排序后取 95% 位置的值
    std::array<float, kHistory> sorted{};
    std::copy(values, values + m_histCount, sorted.begin());
    std::sort(sorted.begin(), sorted.begin() + m_histCount);
    const int index = qMin(m_histCount - 1, int(0.95f * float(m_histCount - 1)));
    stats.p95 = sorted[size_t(index)];
    return stats;
}

FrameProfiler::Stats FrameProfiler::cpuStats() const
{
    return computeStats(m_cpuHist.data());
}

FrameProfiler::Stats FrameProfiler::gpuStats() const
{
    return computeStats(m_gpuHist.data());
}
