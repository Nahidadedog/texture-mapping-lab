#pragma once

#include <QImage>

#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;

// 全景图 -> 立方体贴图的 GPU 烘焙器。
//
// 原理：把等距柱状全景图作为 2D 纹理，用 FBO 依次把立方体的 6 个面
// 设为渲染目标，画一个全屏三角形，片元着色器按"面内坐标 -> 3D 方向 ->
// 经纬度 -> 全景图 uv"采样。整个过程在 GPU 上完成，1024²×6 的面
// 只需几毫秒，而 CPU 逐像素重采样要 1~2 秒（旧实现就在 paintGL 里做这件事，
// 每次切换全景图窗口都会假死）。
//
// 需要 GL 3.3 核心模式。失败时返回 0，调用方可退回 CPU 路径。
class VIEWER_CORE_EXPORT CubeMapBaker
{
public:
    static unsigned int bake(QOpenGLFunctions_3_3_Core* gl, const QImage& panorama, int faceSize);
};
