#pragma once

// 场景渲染器用到的全部 GLSL 源码（GL 3.3 core）。
// 放在单独的翻译单元里，SceneRenderer 只负责状态管理与绘制编排。
namespace SceneShaders {

extern const char* const kPbrVert;
extern const char* const kPbrFrag;
extern const char* const kShadowVert;
extern const char* const kShadowFrag;
extern const char* const kGridVert;
extern const char* const kGridFrag;
extern const char* const kFlatVert;    // 纯色线段 / 三角形（包围盒、地面辅助线）
extern const char* const kFlatFrag;

} // namespace SceneShaders
