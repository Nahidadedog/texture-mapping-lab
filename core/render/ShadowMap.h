#pragma once

#include <QMatrix4x4>
#include <QVector3D>

#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;

// 方向光阴影贴图：一张深度纹理 + FBO + 光源的"视图 x 正交投影"矩阵。
//
// 正交范围按场景 AABB 在光源视图空间里的投影紧致拟合，而不是固定大小的盒子：
// 这样同样 2048² 的纹素都落在有物体的区域，阴影边缘更锐利。
// 纹理开启比较模式（sampler2DShadow），硬件在采样时完成深度比较 + 双线性过滤，
// 着色器里再做 3x3 PCF。
class VIEWER_CORE_EXPORT ShadowMap
{
public:
    ShadowMap() = default;
    ~ShadowMap();
    ShadowMap(const ShadowMap&) = delete;
    ShadowMap& operator=(const ShadowMap&) = delete;

    // 创建 / 重建（尺寸变化时）；需要当前 GL 上下文
    bool ensure(QOpenGLFunctions_3_3_Core* gl, int size);
    void destroy(QOpenGLFunctions_3_3_Core* gl);

    // 用场景世界坐标 AABB 与光源方向计算光源矩阵；同时得到每个纹素覆盖的世界尺寸
    void fitFrustum(const QVector3D& sceneMin, const QVector3D& sceneMax, const QVector3D& lightDir);

    // 绑定为渲染目标并清空深度；返回 false 表示 FBO 不完整
    bool begin(QOpenGLFunctions_3_3_Core* gl);

    unsigned int texture() const { return m_depth; }
    const QMatrix4x4& viewProj() const { return m_viewProj; }
    int size() const { return m_size; }
    float texelWorldSize() const { return m_texelWorldSize; }

private:
    unsigned int m_fbo = 0;
    unsigned int m_depth = 0;
    int m_size = 0;
    QMatrix4x4 m_viewProj;
    float m_texelWorldSize = 0.0f;
};
