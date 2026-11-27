#include <QApplication>
#include <QSurfaceFormat>

#include "MainWindow.h"
#include "PluginManager.h"

int main(int argc, char* argv[])
{
    // 必须在 QApplication 构造前设置默认 OpenGL 格式
    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(format);

    QApplication app(argc, argv);

    MainWindow window;

    PluginManager pluginManager(&window);
    const QString appDir = QCoreApplication::applicationDirPath();
    pluginManager.loadPlugins(appDir + QStringLiteral("/plugins"),
                              appDir + QStringLiteral("/plugin_config.json"));

    window.show();

    // 无界面自检：启动即进入内置演示场景
    if (qEnvironmentVariableIsSet("VIEWER3D_DEMO"))
        window.openDemoScene();

    // 支持命令行直接打开模型：viewer3d.exe model.obj / scene.gltf / scene.glb
    const QStringList args = QCoreApplication::arguments();
    if (args.size() > 1) {
        const QString& path = args[1];
        if (path.endsWith(QStringLiteral(".obj"), Qt::CaseInsensitive))
            window.loadModel(path);
        else if (path.endsWith(QStringLiteral(".gltf"), Qt::CaseInsensitive)
                 || path.endsWith(QStringLiteral(".glb"), Qt::CaseInsensitive))
            window.loadScene(path);
    }

    return QApplication::exec();
}
