#include <QApplication>
#include <QSurfaceFormat>
#include <QTimer>

#include "GLViewport.h"
#include "MainWindow.h"
#include "PluginManager.h"
#include "SceneRenderer.h"

int main(int argc, char* argv[])
{
    // 必须在 QApplication 构造前设置默认 OpenGL 格式
    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    format.setSamples(4);
    QSurfaceFormat::setDefaultFormat(format);

    QApplication app(argc, argv);

    MainWindow window;

    PluginManager pluginManager(&window);
    const QString appDir = QCoreApplication::applicationDirPath();
    pluginManager.loadPlugins(appDir + QStringLiteral("/plugins"),
                              appDir + QStringLiteral("/plugin_config.json"));

    window.show();

    // 命令行：viewer3d [模型路径] [--no-ui] [--select 节点索引] [--debug 视图号]
    //                    [--sun-az 方位角] [--sun-el 高度角] [--shot 截图.png]
    QString modelPath;
    QString shotPath;
    bool hideEditor = false;
    int selectNode = -1;
    int debugView = -1;
    float sunAzimuth = -1.0f;
    float sunElevation = -1.0f;
    const QStringList args = QCoreApplication::arguments();
    for (int i = 1; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg == QLatin1String("--shot") && i + 1 < args.size())
            shotPath = args[++i];
        else if (arg == QLatin1String("--select") && i + 1 < args.size())
            selectNode = args[++i].toInt();
        else if (arg == QLatin1String("--debug") && i + 1 < args.size())
            debugView = args[++i].toInt();
        else if (arg == QLatin1String("--sun-az") && i + 1 < args.size())
            sunAzimuth = args[++i].toFloat();
        else if (arg == QLatin1String("--sun-el") && i + 1 < args.size())
            sunElevation = args[++i].toFloat();
        else if (arg == QLatin1String("--no-ui"))
            hideEditor = true;
        else if (!arg.startsWith(QLatin1String("--")) && modelPath.isEmpty())
            modelPath = arg;
    }

    if (hideEditor && window.context()->viewport)
        window.context()->viewport->setEditorVisible(false);
    if (!modelPath.isEmpty())
        window.loadModel(modelPath);
    if (selectNode >= 0 && window.context()->viewport)
        window.context()->viewport->selectNode(selectNode);
    if (window.context()->viewport && window.context()->viewport->sceneRenderer()) {
        RenderSettings& settings = window.context()->viewport->sceneRenderer()->settings();
        if (debugView >= 0)
            settings.debugView = debugView;
        if (sunAzimuth >= 0.0f)
            settings.sunAzimuth = sunAzimuth;
        if (sunElevation >= 0.0f)
            settings.sunElevation = sunElevation;
    }

    if (!shotPath.isEmpty()) {
        // 等待首帧、纹理与 IBL cubemap 构建完成后再截图（用于自动化验证）
        QTimer::singleShot(3000, &window, [&window, shotPath]() {
            if (window.context()->viewport)
                window.context()->viewport->grabFramebuffer().save(shotPath);
            QCoreApplication::quit();
        });
    }

    return QApplication::exec();
}
