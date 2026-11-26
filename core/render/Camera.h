#pragma once

#include <QMatrix4x4>
#include <QVector3D>

#include "viewer_core_global.h"

// 轨道相机：Maya 风格"绕目标点旋转 / 平移 / 推拉"的纯数学部分。
// GLViewport（OBJ 查看器）和场景渲染器共用同一份相机，
// 编辑器的"聚焦选中物体"也走这里的 frame()。
class VIEWER_CORE_EXPORT OrbitCamera
{
public:
    QVector3D target{0.0f, 0.0f, 0.0f};
    float yawDeg = 45.0f;      // 绕 Y 轴的水平角
    float pitchDeg = 25.0f;    // 仰角，限制在 [-89, 89]
    float distance = 60.0f;    // 到 target 的距离
    float fovDeg = 45.0f;      // 垂直视场角

    QVector3D eye() const;
    QMatrix4x4 viewMatrix() const;
    // 近/远平面随相机距离伸缩：拉近时不会穿模，拉远时也不会被远裁剪面切掉
    QMatrix4x4 projection(float aspectRatio, float sceneRadius = 1.0f) const;

    // 让包围球完整落入视锥：取垂直/水平两个视场角中较小的一个来算距离
    void frame(const QVector3D& center, float radius, float aspectRatio);
    void orbit(float dxPixels, float dyPixels);
    void pan(float dxPixels, float dyPixels);
    void zoom(float wheelSteps);

    void setOrbit(float yaw, float pitch, float dist, const QVector3D& targetPoint);
};
