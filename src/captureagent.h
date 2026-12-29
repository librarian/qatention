#pragma once

#include "core/session.h"

#include <QFutureWatcher>
#include <QJsonObject>
#include <QTimer>

#include <functional>

class CaptureAgent final: public QObject
{
public:
    CaptureAgent(
        aten::Session& session,
        int timeoutMs,
        std::function<void(int)> finish,
        QString language,
        QString keyboard);

    bool ready() const
    {
        return input.isActive();
    }

    void stop();

private:
    aten::Session& session;
    std::function<void(int)> finish;
    QTimer input, refreshTimeout, typing, mouseTimer;

    struct PointerStep
    {
        QPoint position;
        int mask;
    };

    QList<PointerStep> mouseSteps;
    QSize mouseSize;
    void mouse(const QJsonObject& object);
    void sendMouseStep();
    QString text, layout, defaultLanguage, defaultLayout;
    qsizetype typed = 0;
    QFutureWatcher<QJsonObject> worker;
    QByteArray buffer;
    QImage latest;
    qint64 sequence = 0;
    bool provisional = false, pending = false;
    QJsonValue requestId{QJsonValue::Undefined};

    void pollInput();
    void request(const QByteArray& line);
    void reply(QJsonObject response);
    QJsonObject metadata() const;
};
