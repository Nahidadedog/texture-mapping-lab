#include "HelloPlugin.h"

#include <QFileInfo>
#include <QGroupBox>
#include <QPushButton>
#include <QVBoxLayout>

#include "GLViewport.h"
#include "ViewerContext.h"

QWidget* HelloPlugin::createUi()
{
    auto* box = new QGroupBox(pluginName());
    auto* layout = new QVBoxLayout(box);

    auto* btn = new QPushButton(QStringLiteral("线框 / 面片切换"));
    layout->addWidget(btn);
    connect(btn, &QPushButton::clicked, this, [this] {
        GLViewport* vp = m_ctx->viewport;
        vp->setRenderMode(vp->renderMode() == GLViewport::Surface ? GLViewport::Wireframe
                                                                  : GLViewport::Surface);
    });

    // 异步加载示例：loadModel 立即返回（返回值只表示请求已受理），
    // OBJ 解析在工作线程完成，回调 onDone(ok) 一定在 GUI 线程执行，可以直接更新界面。
    auto* load = new QPushButton(QStringLiteral("加载演示球体（异步）"));
    layout->addWidget(load);
    connect(load, &QPushButton::clicked, this, [this] {
        const QString path = ViewerContext::dataPath("obj/demo/smooth_sphere.obj");
        const bool accepted = m_ctx->loadModel(path, [this](bool ok) {
            m_ctx->appendInfo(ok ? QStringLiteral("[hello] 球体加载完成")
                                 : QStringLiteral("[hello] 加载失败"));
        });
        if (!accepted)
            m_ctx->appendInfo(QStringLiteral("[hello] 请求未被受理"));
    });

    return box;   // 返回 nullptr 表示该插件没有面板
}

void HelloPlugin::onModelLoaded()
{
    m_ctx->appendInfo(QStringLiteral("[hello] 已加载 %1").arg(QFileInfo(m_ctx->currentModelPath).fileName()));
}
