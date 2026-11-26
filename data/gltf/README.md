# 示例 glTF 模型

三个模型都来自 Khronos Group 的官方示例仓库，只保留本项目用得到的那一种格式（去掉了截图和其他变体），
用来覆盖 glTF 加载器的不同路径：

| 目录 | 文件 | 覆盖点 |
|---|---|---|
| `Box/` | `Box.gltf` + `Box0.bin`（外部 buffer） | `.gltf` 文本格式 + 外部 `.bin`、节点带 `matrix`（非 TRS）、组节点 |
| `Duck/` | `Duck.glb` | `.glb` 二进制容器、baseColor 贴图 |
| `DamagedHelmet/` | `DamagedHelmet.glb` | 完整 PBR 贴图组：baseColor / metallic-roughness (ORM) / normal / emissive |

来源：https://github.com/KhronosGroup/glTF-Sample-Models （新版整理在 https://github.com/KhronosGroup/glTF-Sample-Assets ）。

## 版权与许可（原样保留上游声明）

- **DamagedHelmet**：glTF 版本 © 2018 ctxwing，CC BY 4.0 International；
  原始模型 © 2016 theblueturtle_，CC BY-NC 4.0 International（**非商业**用途）。
- **Duck**：Copyright 2006 Sony Computer Entertainment Inc.，SCEA Shared Source License, Version 1.0。
- **Box**：Donated by Norbert Nopper for glTF testing（Khronos 示例仓库）。

这几个文件只用于学习、课程实验和渲染器测试；要商用请自行替换模型并核对上游许可。
