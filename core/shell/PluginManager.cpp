#include "PluginManager.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QPluginLoader>

#include "MainWindow.h"
#include "PluginInterface.h"

PluginManager::~PluginManager()
{
    // 销毁 QPluginLoader 会卸载 DLL 并删除插件实例。
    // MainWindow 的析构函数体在这之前已经调用过 onDestroy()，所以这里不需要再通知插件。
    qDeleteAll(m_loaders);
}

int PluginManager::loadPlugins(MainWindow* window)
{
    const QDir pluginDir(QCoreApplication::applicationDirPath() + QStringLiteral("/plugins"));
    if (!pluginDir.exists()) {
        qWarning() << "plugins 目录不存在:" << pluginDir.absolutePath();
        return 0;
    }

    int loaded = 0;
    const QStringList files = pluginDir.entryList(
        {QStringLiteral("*.dll"), QStringLiteral("*.so"), QStringLiteral("*.dylib")}, QDir::Files);
    for (const QString& fileName : files) {
        const QString path = pluginDir.absoluteFilePath(fileName);
        auto* loader = new QPluginLoader(path);
        QObject* root = loader->instance();
        if (!root) {
            qWarning() << "插件加载失败:" << fileName << loader->errorString();
            delete loader;
            continue;
        }
        PluginInterface* plugin = qobject_cast<PluginInterface*>(root);
        if (!plugin) {
            qWarning() << "不是有效的查看器插件（缺少 PluginInterface）:" << fileName;
            loader->unload();
            delete loader;
            continue;
        }
        m_loaders.append(loader);
        window->registerPlugin(plugin);
        ++loaded;
        qInfo().noquote() << "已加载插件:" << plugin->pluginName() << "  (" << fileName << ")";
    }
    return loaded;
}
