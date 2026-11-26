#pragma once

#include <QImage>
#include <QString>
#include <QStringList>

#include <array>
#include <vector>

#include "TextureFilter.h"
#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;

// OpenGL 纹理工具（需要当前 GL 上下文）。
// 纯枚举/文案部分已拆到 TextureFilter.h，插件按需包含。
namespace TextureUtils {

// ---------------- 2D 纹理 ----------------

// CPU 版 mipmap 金字塔（逐层平滑缩放）。只有"按层级着色"调试模式才需要，
// 常规路径直接用 GPU 的 glGenerateMipmap（不占 CPU，也不用逐层上传）。
VIEWER_CORE_EXPORT std::vector<QImage> buildMipChain(const QImage& image, bool tintLevels = false);

// 生成纹理对象并上传：默认交给 GPU 生成 mipmap；tintLevels=true 时走 CPU 链。
// 注意：图像不做上下翻转，翻转统一放在着色器里（省掉一次整图拷贝）。
VIEWER_CORE_EXPORT unsigned int createTexture2D(QOpenGLFunctions_3_3_Core* gl, const QImage& image,
                                                bool tintLevels = false);

// 给当前绑定到 target 的纹理设置过滤方式
VIEWER_CORE_EXPORT void applyFilter(QOpenGLFunctions_3_3_Core* gl, unsigned int target, Filter f);

// 程序生成的棋盘格（最容易观察走样与 mipmap 效果）
VIEWER_CORE_EXPORT QImage makeCheckerboard(int size = 512, int cell = 32);

// ---------------- 立方体贴图（环境映射） ----------------

// CPU 路径：把等距柱状全景图（2:1）逐像素重采样成 6 个面。
// 1024²×6 实测约 400 ms，GPU 烘焙约 110 ms；仅在 GPU 烘焙不可用时兜底。
// 顺序与 OpenGL 一致：+X, -X, +Y, -Y, +Z, -Z
VIEWER_CORE_EXPORT std::array<QImage, 6> equirectToCubeFaces(const QImage& panorama, int faceSize);

// CPU 路径：转换并上传为 GL_TEXTURE_CUBE_MAP，返回纹理 id（失败返回 0）
VIEWER_CORE_EXPORT unsigned int createCubeMapFromPanorama(QOpenGLFunctions_3_3_Core* gl,
                                                          const QImage& panorama, int faceSize = 1024);

// ---------------- 资源路径 ----------------
VIEWER_CORE_EXPORT QString dataDir();                          // <exe 所在目录>/data
VIEWER_CORE_EXPORT QStringList listImages(const QString& dir); // 目录下 png/jpg/bmp 的绝对路径

} // namespace TextureUtils
