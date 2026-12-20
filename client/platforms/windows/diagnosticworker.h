#pragma once

#include <QThread>
#include <QTimer>
#include <functional>
#include <utility>

class DiagnosticWorker final : public QThread
{
public:
    explicit DiagnosticWorker(std::function<int()> sample) : m_sample(std::move(sample))
    {
    }
    ~DiagnosticWorker() override
    {
        quit();
        wait();
    }

private:
    void run() override
    {
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &timer, [&] { timer.start(m_sample()); });
        timer.start(0);
        exec();
    }

    std::function<int()> m_sample;
};
