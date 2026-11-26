#include "TextureFilter.h"

namespace TextureUtils {

QList<Filter> allFilters()
{
    return {Filter::Nearest, Filter::Linear,
            Filter::NearestMipmapNearest, Filter::LinearMipmapNearest,
            Filter::NearestMipmapLinear, Filter::LinearMipmapLinear};
}

QString filterName(Filter f)
{
    switch (f) {
    case Filter::Nearest:              return QStringLiteral("GL_NEAREST");
    case Filter::Linear:               return QStringLiteral("GL_LINEAR");
    case Filter::NearestMipmapNearest: return QStringLiteral("GL_NEAREST_MIPMAP_NEAREST");
    case Filter::LinearMipmapNearest:  return QStringLiteral("GL_LINEAR_MIPMAP_NEAREST");
    case Filter::NearestMipmapLinear:  return QStringLiteral("GL_NEAREST_MIPMAP_LINEAR");
    case Filter::LinearMipmapLinear:   return QStringLiteral("GL_LINEAR_MIPMAP_LINEAR");
    }
    return {};
}

QString filterDescription(Filter f)
{
    switch (f) {
    case Filter::Nearest:
        return QStringLiteral("最近点采样，不用 mipmap：远处闪烁、摩尔纹最严重");
    case Filter::Linear:
        return QStringLiteral("双线性采样，不用 mipmap：近处平滑，远处仍有摩尔纹");
    case Filter::NearestMipmapNearest:
        return QStringLiteral("选最近一层 mipmap + 最近点：远处不闪，但层与层之间有明显分界");
    case Filter::LinearMipmapNearest:
        return QStringLiteral("选最近一层 mipmap + 双线性：层内平滑，层间仍有分界线");
    case Filter::NearestMipmapLinear:
        return QStringLiteral("相邻两层 mipmap 线性混合 + 最近点：层间过渡平滑，层内略有颗粒");
    case Filter::LinearMipmapLinear:
        return QStringLiteral("三线性过滤：两层各双线性再混合，远近都平滑，画质最好");
    }
    return {};
}

unsigned int glMinFilter(Filter f)
{
    switch (f) {
    case Filter::Nearest:              return 0x2600; // GL_NEAREST
    case Filter::Linear:               return 0x2601; // GL_LINEAR
    case Filter::NearestMipmapNearest: return 0x2700; // GL_NEAREST_MIPMAP_NEAREST
    case Filter::LinearMipmapNearest:  return 0x2701; // GL_LINEAR_MIPMAP_NEAREST
    case Filter::NearestMipmapLinear:  return 0x2702; // GL_NEAREST_MIPMAP_LINEAR
    case Filter::LinearMipmapLinear:   return 0x2703; // GL_LINEAR_MIPMAP_LINEAR
    }
    return 0x2601;
}

unsigned int glMagFilter(Filter f)
{
    // 放大（纹素比像素大）时不存在"更小的层"，只能用 NEAREST 或 LINEAR。
    // 这里让放大方式与缩小方式的"层内采样"保持一致。
    switch (f) {
    case Filter::Nearest:
    case Filter::NearestMipmapNearest:
    case Filter::NearestMipmapLinear:
        return 0x2600; // GL_NEAREST
    default:
        return 0x2601; // GL_LINEAR
    }
}

bool usesMipmap(Filter f)
{
    return f != Filter::Nearest && f != Filter::Linear;
}

} // namespace TextureUtils
