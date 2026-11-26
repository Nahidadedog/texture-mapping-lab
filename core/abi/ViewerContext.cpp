#include "ViewerContext.h"

#include <QBoxLayout>
#include <QCoreApplication>
#include <QPlainTextEdit>
#include <QSizePolicy>

void ViewerContext::appendInfo(const QString& text)
{
    if (infoDisplay)
        infoDisplay->appendPlainText(text);
}

bool ViewerContext::loadModel(const QString& path, std::function<void(bool)> onDone)
{
    if (m_modelLoader)
        return m_modelLoader(path, std::move(onDone));
    return false;
}

void ViewerContext::addPanel(QWidget* panel)
{
    if (!panel)
        return;
    if (!m_panelHost) {
        panel->deleteLater();
        return;
    }
    const bool expand = panel->sizePolicy().verticalPolicy() & QSizePolicy::ExpandFlag;
    // 布局末尾是一个 stretch，面板要插在它前面
    const int index = m_panelHost->count() > 0 ? m_panelHost->count() - 1 : 0;
    m_panelHost->insertWidget(index, panel, expand ? 100 : 0);
}

void ViewerContext::setModelLoader(std::function<bool(const QString&, std::function<void(bool)>)> loader)
{
    m_modelLoader = std::move(loader);
}

void ViewerContext::setPanelHost(QBoxLayout* layout)
{
    m_panelHost = layout;
}

QString ViewerContext::dataPath(const QString& relative)
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/data/") + relative;
}
