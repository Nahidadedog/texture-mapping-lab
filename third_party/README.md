# 第三方依赖与许可

| 库 | 版本 | 用途 | 许可 |
| --- | --- | --- | --- |
| [cgltf](https://github.com/jkuhlmann/cgltf) | master（2026-11） | glTF 2.0 解析（单头文件） | MIT，见 `cgltf/LICENSE` |
| [Dear ImGui](https://github.com/ocornut/imgui) | v1.91.9b | 视口内编辑器 UI（OpenGL3 后端） | MIT，见 `imgui/LICENSE.txt` |

两个库均以源码形式内置，无需额外下载；CMake 会自动编译 `imgui` 静态库，
`cgltf` 以 `CGLTF_IMPLEMENTATION` 形式编入 `viewer_core`。
