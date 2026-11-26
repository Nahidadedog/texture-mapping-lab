#pragma once

#include <QString>

#include "viewer_core_global.h"

class Scene;

// glTF 2.0 场景加载（.gltf / .glb，基于 cgltf）。
// 支持：节点层次、多网格、PBR 金属度-粗糙度材质（含 baseColor/MR/normal/AO/emissive 贴图）、
// KHR_lights_punctual 灯光；暂不支持蒙皮、动画与 Draco 压缩。
class VIEWER_CORE_EXPORT GltfLoader
{
public:
    static bool load(const QString& path, Scene* scene, QString* errorMessage = nullptr);
};
