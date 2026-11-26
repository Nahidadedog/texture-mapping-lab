#pragma once

#include <QList>
#include <QString>

#include "viewer_core_global.h"

class MainWindow;
class QPluginLoader;

// 插件宿主：扫描 <exe 目录>/plugins 下的动态库，加载实现了 PluginInterface 的实例。
// 由 MainWindow 持有，保证析构顺序为"先通知插件 onDestroy，再卸载 DLL"。
class VIEWER_CORE_EXPORT PluginManager
{
public:
    PluginManager() = default;
    ~PluginManager();

    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    // 加载所有插件并注册到主窗口；返回成功加载的插件数量
    int loadPlugins(MainWindow* window);

private:
    QList<QPluginLoader*> m_loaders;
};
