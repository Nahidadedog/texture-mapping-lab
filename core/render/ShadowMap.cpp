#include "ShadowMap.h"

#include <QDebug>
#include <QOpenGLFunctions_3_3_Core>

#include <QtMath>

ShadowMap::~ShadowMap()
{
    // GL 对象由 SceneRenderer 在上下文仍 current 时显式释放
}

bool ShadowMap::ensure(QOpenGLFunctions_3_3_Core* gl, int size)
{
    if (!gl || size <= 0)
        return false;
    if (m_depth && size == m_size)
        return true;
    // 可能在 paintGL 中途被调用：记下当前绑定的绘制 FBO（QOpenGLWidget 的不是 0），结束时还原
    GLint previousFbo = 0;
    gl->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
    destroy(gl);
    m_size = size;

    gl->glGenTextures(1, &m_depth);
    gl->glBindTexture(GL_TEXTURE_2D, m_depth);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, size, size, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    // 比较 + 线性过滤 = 硬件 2x2 PCF；边界夹紧避免范围外取到脏数据
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);

    gl->glGenFramebuffers(1, &m_fbo);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_depth, 0);
    // 纯深度 FBO：不挂颜色附件
    gl->glDrawBuffer(GL_NONE);
    gl->glReadBuffer(GL_NONE);
    const GLenum status = gl->glCheckFramebufferStatus(GL_FRAMEBUFFER);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, GLuint(previousFbo));
    gl->glBindTexture(GL_TEXTURE_2D, 0);

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        qWarning() << "ShadowMap: 深度 FBO 不完整，状态" << Qt::hex << status << "，阴影将不可用";
        destroy(gl);
        return false;
    }
    return true;
}

void ShadowMap::destroy(QOpenGLFunctions_3_3_Core* gl)
{
    if (gl) {
        if (m_fbo)
            gl->glDeleteFramebuffers(1, &m_fbo);
        if (m_depth)
            gl->glDeleteTextures(1, &m_depth);
    }
    m_fbo = 0;
    m_depth = 0;
    m_size = 0;
}

void ShadowMap::fitFrustum(const QVector3D& sceneMin, const QVector3D& sceneMax, const QVector3D& lightDir)
{
    const QVector3D center = (sceneMin + sceneMax) * 0.5f;
    const float radius = qMax(0.001f, (sceneMax - sceneMin).length() * 0.5f);

    QVector3D dir = lightDir;
    if (dir.lengthSquared() < 1e-8f)
        dir = QVector3D(0.0f, 1.0f, 0.0f);
    dir.normalize();
    // 光线接近竖直时 up 不能与视线平行
    const QVector3D up = qAbs(dir.y()) > 0.99f ? QVector3D(1.0f, 0.0f, 0.0f) : QVector3D(0.0f, 1.0f, 0.0f);

    QMatrix4x4 view;
    view.lookAt(center + dir * radius * 2.0f, center, up);

    // 把 8 个包围盒角点变换到光源视图空间，取它们的 x/y 范围和 z 范围
    float minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f;
    float nearZ = -1e30f, farZ = 1e30f;   // 视图空间里相机看向 -Z：nearZ 是最靠近相机的 z
    for (int k = 0; k < 8; ++k) {
        const QVector3D corner(k & 1 ? sceneMax.x() : sceneMin.x(), k & 2 ? sceneMax.y() : sceneMin.y(),
                               k & 4 ? sceneMax.z() : sceneMin.z());
        const QVector3D p = view.map(corner);
        minX = qMin(minX, p.x());
        maxX = qMax(maxX, p.x());
        minY = qMin(minY, p.y());
        maxY = qMax(maxY, p.y());
        nearZ = qMax(nearZ, p.z());
        farZ = qMin(farZ, p.z());
    }
    const float padding = radius * 0.05f;
    QMatrix4x4 proj;
    proj.ortho(minX - padding, maxX + padding, minY - padding, maxY + padding,
               qMax(0.01f, -nearZ + padding), -farZ + padding);
    m_viewProj = proj * view;
    m_texelWorldSize = (maxX - minX + 2.0f * padding) / float(m_size > 0 ? m_size : 1);
}

bool ShadowMap::begin(QOpenGLFunctions_3_3_Core* gl)
{
    if (!gl || !m_fbo)
        return false;
    gl->glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    gl->glViewport(0, 0, m_size, m_size);
    gl->glDepthMask(GL_TRUE);
    gl->glClearDepth(1.0);
    gl->glClear(GL_DEPTH_BUFFER_BIT);
    return true;
}
