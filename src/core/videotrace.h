#pragma once
#include <QFile>
#include <QImage>
#include <QJsonObject>

namespace aten {
QByteArray imageHash(const QImage& image);

class VideoTrace
{
public:
    bool start(const QString& path);

    void stop()
    {
        file.close();
    }

    bool active() const
    {
        return file.isOpen();
    }

    bool record(QJsonObject event);
    bool recordVideo(
        const QByteArray& packet,
        quint32 encoding,
        const QImage& image,
        bool changed,
        int x = 0,
        int y = 0);

private:
    QFile file;
};

struct ReplayResult
{
    int packets = 0, compared = 0, mismatches = 0;
    QByteArray finalHash;
};

ReplayResult verifyVideoTrace(const QString& path, const QString& output = {});

// Replays a bounded trace offline and compares every recorded output hash.
QString replayVideoTrace(const QString& path, const QString& output = {});
}   // namespace aten
