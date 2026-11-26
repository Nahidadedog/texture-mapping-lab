#include "Camera.h"

#include <QtMath>

QVector3D OrbitCamera::eye() const
{
    const float yaw = qDegreesToRadians(yawDeg);
    const float pitch = qDegreesToRadians(pitchDeg);
    const QVector3D dir(qCos(pitch) * qSin(yaw), qSin(pitch), qCos(pitch) * qCos(yaw));
    return target + dir * distance;
}

QMatrix4x4 OrbitCamera::viewMatrix() const
{
    QMatrix4x4 view;
    view.lookAt(eye(), target, QVector3D(0.0f, 1.0f, 0.0f));
    return view;
}

QMatrix4x4 OrbitCamera::projection(float aspectRatio, float sceneRadius) const
{
    QMatrix4x4 proj;
    const float aspect = aspectRatio > 0.0f ? aspectRatio : 1.0f;
    proj.perspective(fovDeg, aspect, distance / 100.0f, distance * 100.0f + sceneRadius * 4.0f);
    return proj;
}

void OrbitCamera::frame(const QVector3D& center, float radius, float aspectRatio)
{
    target = center;
    const float safeRadius = qMax(radius, 0.001f);
    const float halfVert = qDegreesToRadians(fovDeg) * 0.5f;
    const float halfHoriz = qAtan(qTan(halfVert) * (aspectRatio > 0.0f ? aspectRatio : 1.0f));
    // 用较小的半视场角计算距离，保证宽高比极端时球也不会被裁掉
    const float halfFov = qMin(halfVert, halfHoriz);
    distance = safeRadius / qSin(halfFov) * 1.1f;
    distance = qBound(0.01f, distance, 1e6f);
}

void OrbitCamera::orbit(float dxPixels, float dyPixels)
{
    yawDeg += dxPixels * 0.5f;
    pitchDeg = qBound(-89.0f, pitchDeg + dyPixels * 0.5f, 89.0f);
}

void OrbitCamera::pan(float dxPixels, float dyPixels)
{
    const QVector3D viewDir = (target - eye()).normalized();
    const QVector3D right = QVector3D::crossProduct(viewDir, QVector3D(0.0f, 1.0f, 0.0f)).normalized();
    const QVector3D up = QVector3D::crossProduct(right, viewDir);
    const float scale = distance * 0.0015f;
    target += (-dxPixels * right + dyPixels * up) * scale;
}

void OrbitCamera::zoom(float wheelSteps)
{
    distance *= float(qPow(0.9, wheelSteps));
    distance = qBound(0.01f, distance, 1e6f);
}

void OrbitCamera::setOrbit(float yaw, float pitch, float dist, const QVector3D& targetPoint)
{
    yawDeg = yaw;
    pitchDeg = qBound(-89.0f, pitch, 89.0f);
    distance = qBound(0.01f, dist, 1e6f);
    target = targetPoint;
}
