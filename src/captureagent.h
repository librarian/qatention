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
        aten::Media& media,
        std::function<QString(const QString&)> attach,
        int timeoutMs,
        std::function<void(int)> finish,
        QString language,
        QString keyboard);

    bool ready() const
    {
        return input.isActive();
    }

    void stop();
    void announce();

private:
    aten::Session& session;
    aten::Media& media;
    std::function<QString(const QString&)> attach;
    enum class MediaRequest
    {
        None,
        Mount,
        Unmount
    };
    MediaRequest mediaRequest = MediaRequest::None;
    bool awaitingPower = false;
    int quality = 11, mode = 0, fps = 10, fullSeconds = 5;
    void mediaChanged();
    void power(const QString& action);
    void display(const QJsonObject& object);
    QJsonObject controls() const;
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
