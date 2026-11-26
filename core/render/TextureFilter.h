#pragma once

#include <QList>
#include <QString>

#include "viewer_core_global.h"

// 纹理过滤方式（纯数据，不依赖 OpenGL / QImage）。
// 只需要一个枚举的插件（例如 mipmap 面板）包含这个头就够了，
// 不必把整套 GL 纹理上传工具拖进编译单元。
namespace TextureUtils {

enum class Filter {
    Nearest,              // GL_NEAREST                ：取最近的 1 个纹素，不用 mipmap
    Linear,               // GL_LINEAR                 ：取最近 4 个纹素做双线性插值，不用 mipmap
    NearestMipmapNearest, // GL_NEAREST_MIPMAP_NEAREST ：选最接近的 1 层 mipmap，层内取最近纹素
    LinearMipmapNearest,  // GL_LINEAR_MIPMAP_NEAREST  ：选最接近的 1 层 mipmap，层内双线性
    NearestMipmapLinear,  // GL_NEAREST_MIPMAP_LINEAR  ：取相邻 2 层 mipmap，层内最近纹素，层间线性混合
    LinearMipmapLinear    // GL_LINEAR_MIPMAP_LINEAR   ：三线性过滤，2 层各做双线性再层间混合，效果最好
};

VIEWER_CORE_EXPORT QList<Filter> allFilters();
VIEWER_CORE_EXPORT QString filterName(Filter f);         // 如 "GL_LINEAR_MIPMAP_LINEAR"
VIEWER_CORE_EXPORT QString filterDescription(Filter f);  // 中文说明
VIEWER_CORE_EXPORT unsigned int glMinFilter(Filter f);   // GL 缩小过滤枚举值
VIEWER_CORE_EXPORT unsigned int glMagFilter(Filter f);   // 与之搭配的放大过滤（放大只能 NEAREST/LINEAR）
VIEWER_CORE_EXPORT bool usesMipmap(Filter f);

} // namespace TextureUtils
