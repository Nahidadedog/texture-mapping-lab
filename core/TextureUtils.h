#pragma once

// 兼容用伞头文件：等价于同时包含 TextureFilter.h + GlTexture.h。
// 新代码建议按需只包含其中一个：
//   #include "TextureFilter.h"  —— 只要枚举/文案，不依赖 OpenGL
//   #include "GlTexture.h"       —— 需要真正创建/上传纹理
#include "GlTexture.h"
#include "TextureFilter.h"
