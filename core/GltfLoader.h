#pragma once

#include <QString>

#include "viewer_core_global.h"

class RenderScene;
class QOpenGLFunctions_3_3_Core;

// glTF 2.0 加载器（cgltf 实现）：支持 .gltf(+外部 .bin/贴图) 与 .glb，
// 解析节点层级、TRS 变换、多图元网格与金属度-粗糙度 PBR 材质。
// 纹理经 QImage 解码后上传：baseColor/emissive 用 sRGB 内格式，其余线性。
// 不支持皮肤/动画（静态场景编辑器）。
namespace GltfLoader {

// gl 必须处于当前上下文（调用方 makeCurrent），纹理解码后立即上传。
VIEWER_CORE_EXPORT bool load(const QString& path, RenderScene& scene,
                             QOpenGLFunctions_3_3_Core* gl, QString* error = nullptr);

} // namespace GltfLoader