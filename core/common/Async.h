#pragma once

#include <QObject>
#include <QPointer>
#include <QRunnable>
#include <QThreadPool>

#include <functional>
#include <utility>

// 轻量异步工具：把耗时 job 丢到全局线程池，完成后把 continuation 投递回
// guard 所在线程（通常是 GUI 线程）。guard 被销毁后 continuation 不再执行，
// 避免回调里访问悬空对象。
//
// 用法：
//   auto result = std::make_shared<LoadResult>();
//   async_util::run(this,
//       [path, result] { result->mesh = Mesh::load(path); },   // 工作线程
//       [this, result] { apply(result->mesh); });              // GUI 线程
namespace async_util {

inline void run(QObject* guard, std::function<void()> job, std::function<void()> continuation)
{
    class Task final : public QRunnable
    {
    public:
        Task(QObject* guard, std::function<void()> job, std::function<void()> continuation)
            : m_guard(guard), m_job(std::move(job)), m_continuation(std::move(continuation))
        {
            setAutoDelete(true);
        }

        void run() override
        {
            m_job();
            QPointer<QObject> guard = m_guard;
            if (!guard)
                return;
            QMetaObject::invokeMethod(guard, [guard, continuation = std::move(m_continuation)] {
                if (guard)
                    continuation();
            }, Qt::QueuedConnection);
        }

    private:
        QPointer<QObject> m_guard;
        std::function<void()> m_job;
        std::function<void()> m_continuation;
    };

    QThreadPool::globalInstance()->start(new Task(guard, std::move(job), std::move(continuation)));
}

} // namespace async_util
