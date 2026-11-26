cmake_minimum_required(VERSION 3.21)
project(viewer3d_qt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC OFF)                  # 项目里没有 .ui 文件，不必每次构建扫描
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # 生成 compile_commands.json（clangd / 复现编译问题）

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets)
find_package(OpenGL QUIET)   # tools/bench 用系统 GL 库读显卡名；找不到也不影响主体构建

set(VIEWER3D_BIN_DIR    ${CMAKE_BINARY_DIR}/bin)
set(VIEWER3D_PLUGIN_DIR ${VIEWER3D_BIN_DIR}/plugins)

# Linux：exe 与 libviewer_core.so 同在 bin/，插件在 bin/plugins/，
# 用相对 RPATH 让整个 bin/ 目录拷到别处也能直接运行
if(UNIX AND NOT APPLE)
    set(CMAKE_BUILD_RPATH "\$ORIGIN;\$ORIGIN/..")
endif()

# 统一编译警告：MSVC 用 /W4 + /permissive-，GCC/Clang 用 -Wall -Wextra。
# /utf-8 保证源码里的中文在 MSVC 下按 UTF-8 解析（否则会按系统 GBK 解码成乱码）。
function(viewer3d_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# 普通目标：exe/dll 输出到 bin/
function(viewer3d_set_output target)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${VIEWER3D_BIN_DIR}
        LIBRARY_OUTPUT_DIRECTORY ${VIEWER3D_BIN_DIR}
        ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
    foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        string(TOUPPER ${cfg} CFG)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${CFG} ${VIEWER3D_BIN_DIR}
            LIBRARY_OUTPUT_DIRECTORY_${CFG} ${VIEWER3D_BIN_DIR}
            ARCHIVE_OUTPUT_DIRECTORY_${CFG} ${CMAKE_BINARY_DIR}/lib)
    endforeach()
endfunction()

# 插件目标：DLL 输出到 bin/plugins/，链接核心库
function(viewer3d_add_plugin target)
    add_library(${target} SHARED ${ARGN})
    target_link_libraries(${target} PRIVATE viewer_core Qt6::Widgets)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${VIEWER3D_PLUGIN_DIR}
        LIBRARY_OUTPUT_DIRECTORY ${VIEWER3D_PLUGIN_DIR})
    foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        string(TOUPPER ${cfg} CFG)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${CFG} ${VIEWER3D_PLUGIN_DIR}
            LIBRARY_OUTPUT_DIRECTORY_${CFG} ${VIEWER3D_PLUGIN_DIR})
    endforeach()
    viewer3d_set_warnings(${target})
endfunction()

# 可执行程序：构建后自动部署 Qt 运行库到 bin/（同时扫描核心库，否则会漏 OpenGL 模块）
function(viewer3d_deploy target)
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND Qt6::windeployqt --no-translations --no-system-d3d-compiler --no-opengl-sw
                    $<TARGET_FILE:${target}> $<TARGET_FILE:viewer_core>
            COMMENT "windeployqt ${target}")
    endif()
endfunction()

# 运行时文件（插件配置 + data 素材）统一拷贝到 bin/。
# 逐文件 copy_if_different：只拷贝内容有变化的文件，避免 35MB 素材
# 在每次增量构建时被整目录重拷一遍。
# 注意：不能把这些命令直接塞进 add_custom_target——文件数多时 MSBuild 的
# 自定义生成命令行会超长（表现为退出码 9009），所以先生成一个 CMake 脚本再执行。
file(GLOB_RECURSE _viewer3d_data_files CONFIGURE_DEPENDS
     RELATIVE "${CMAKE_SOURCE_DIR}/data" "${CMAKE_SOURCE_DIR}/data/*")
set(_viewer3d_sync_script "${CMAKE_BINARY_DIR}/sync_runtime.cmake")
file(WRITE "${_viewer3d_sync_script}"
     "file(MAKE_DIRECTORY \"${VIEWER3D_BIN_DIR}\")\n"
     "file(MAKE_DIRECTORY \"${VIEWER3D_BIN_DIR}/data\")\n"
     "file(COPY_FILE \"${CMAKE_SOURCE_DIR}/plugin_config.json\" \"${VIEWER3D_BIN_DIR}/plugin_config.json\" ONLY_IF_DIFFERENT)\n")
foreach(_file ${_viewer3d_data_files})
    # COPY_FILE 不会自动创建目标子目录：首次加入新的 data 子目录（如 gltf/Box）时必须先 MAKE_DIRECTORY
    get_filename_component(_dest_dir "${VIEWER3D_BIN_DIR}/data/${_file}" DIRECTORY)
    file(APPEND "${_viewer3d_sync_script}"
         "file(MAKE_DIRECTORY \"${_dest_dir}\")\n"
         "file(COPY_FILE \"${CMAKE_SOURCE_DIR}/data/${_file}\" \"${VIEWER3D_BIN_DIR}/data/${_file}\" ONLY_IF_DIFFERENT)\n")
endforeach()
add_custom_target(viewer3d_runtime ALL
    COMMAND ${CMAKE_COMMAND} -P "${_viewer3d_sync_script}"
    COMMENT "Sync runtime data to bin/")

# ------------------------------------------------------------
# Dear ImGui：编辑器界面（场景层级 / 材质 / 光照 / 帧耗时窗口）。
# 固定 v1.91.9（1.92 起改了字体系统与部分 API）。默认用 FetchContent 拉取源码；
# 网络受限或想离线构建时：cmake -D VIEWER3D_IMGUI_DIR=<imgui 源码目录> ...
# ImGui 自带 CMakeLists 但选项繁多，这里只编用得到的几个 .cpp + OpenGL3 后端，
# 以静态库方式链进 viewer_core（不暴露给插件，所以是 PRIVATE）。
# ------------------------------------------------------------
set(VIEWER3D_IMGUI_TAG "v1.91.9" CACHE STRING "Dear ImGui git tag（FetchContent 用）")
set(VIEWER3D_IMGUI_DIR "" CACHE PATH "Dear ImGui 源码目录（留空则由 FetchContent 下载）")
if(NOT VIEWER3D_IMGUI_DIR)
    include(FetchContent)
    FetchContent_Declare(imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG ${VIEWER3D_IMGUI_TAG}
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(imgui)
    set(VIEWER3D_IMGUI_DIR ${imgui_SOURCE_DIR})
endif()
if(NOT EXISTS "${VIEWER3D_IMGUI_DIR}/imgui.h")
    message(FATAL_ERROR "找不到 Dear ImGui 源码：VIEWER3D_IMGUI_DIR=${VIEWER3D_IMGUI_DIR}")
endif()
add_library(imgui STATIC
    "${VIEWER3D_IMGUI_DIR}/imgui.cpp"
    "${VIEWER3D_IMGUI_DIR}/imgui_draw.cpp"
    "${VIEWER3D_IMGUI_DIR}/imgui_tables.cpp"
    "${VIEWER3D_IMGUI_DIR}/imgui_widgets.cpp"
    "${VIEWER3D_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp")
target_include_directories(imgui PUBLIC
    "${VIEWER3D_IMGUI_DIR}"
    "${VIEWER3D_IMGUI_DIR}/backends")
if(MSVC)
    # 第三方代码不按本项目的 /W4 标准改，关掉警告，/utf-8 仍需要（源码里有 UTF-8 字符串）
    target_compile_options(imgui PRIVATE /utf-8 /wd4100 /wd4189 /wd4244 /wd4245 /wd4456 /wd4457 /wd4458 /wd4459)
else()
    target_compile_options(imgui PRIVATE -w)
endif()
if(WIN32)
    target_link_libraries(imgui PUBLIC opengl32)   # OpenGL3 后端自带函数加载器，需要 wglGetProcAddress
elseif(APPLE)
    find_library(FRAMEWORK OpenGL)
    target_link_libraries(imgui PUBLIC ${FRAMEWORK})
else()
    find_package(OpenGL REQUIRED)
    target_link_libraries(imgui PUBLIC OpenGL::GL)
endif()
set_property(TARGET imgui PROPERTY FOLDER "third_party")

add_subdirectory(core)      # 内核：abi / model / render / shell（DLL）
add_subdirectory(scenes)    # 场景库：任务1走廊、任务2环境映射控件（静态库）
add_subdirectory(app)       # 主程序 viewer3d.exe（任务3：插件化 3D 模型查看器）
add_subdirectory(demos)     # 独立演示：task1_mipmap.exe、task2_envmap.exe
add_subdirectory(plugins)   # 插件：自动扫描 plugins/ 下每个含 CMakeLists.txt 的子目录
add_subdirectory(tools)     # 开发期工具：viewer_bench（性能对比），可用 -DVIEWER3D_BUILD_TOOLS=OFF 关闭
