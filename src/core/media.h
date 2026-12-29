#pragma once
#include "mediaprotocol.h"
#include "scsi.h"

#include <QFile>
#include <QNetworkRequest>
#include <QObject>
#include <QPointer>
#include <QSslSocket>
#include <QTimer>

#include <optional>

class QWebSocket;

namespace aten {
class Media: public QObject
{
    Q_OBJECT
public:
    explicit Media(QObject* parent = nullptr);
    ~Media() override;
    void mount(
        const Launch& endpoint,
        bool allowUntrusted,
        const QString& path,
        const QSslCertificate& trustedCertificate = QSslCertificate());
    void openSupermicro(
        const QNetworkRequest& request,
        const QByteArray& ticket,
        const std::optional<QString>& path = std::nullopt);
    void mountOpenBmc(const QNetworkRequest& request, const QString& path);
    void mountMegaRac(
        const QNetworkRequest& request,
        const QByteArray& token,
        const QString& path);
    void unmount();
    void probe(
        const Launch& endpoint,
        bool allowUntrusted,
        const QSslCertificate& trustedCertificate = QSslCertificate());

    bool busy() const
    {
        return phase != Idle;
    }

    bool mounted() const
    {
        return phase == Serving;
    }

    bool hasImage() const
    {
        return cd != nullptr;
    }

    bool probing() const
    {
        return probeOnly && phase == Health;
    }

    QString status() const
    {
        return message;
    }

    QString path() const
    {
        return isoPath;
    }

signals:
    void changed();
    void diagnostic(const QString& message);

private:
    enum Phase
    {
        Idle,
        Health,
        Initialize,
        DataConnect,
        PostHealth,
        Attach,
        Serving,
        Detach
    } phase = Idle;

    Launch launch;
    QSslCertificate trustedCertificate;
    bool certificateMatches() const;
    bool trust = false, probeOnly = false;
    QString message = "No media mounted", isoPath;
    QPointer<QSslSocket> channel, data;
    QPointer<QWebSocket> mediaSocket, webChannel;
    QNetworkRequest webRequest;
    QByteArray webTicket;
    void openWebChannel();
    void consumeNbd();
    bool nbd = false;
    bool noZeroes = false;
    void closeWebChannel();
    quint8 megaRacInstance = 0;
    QByteArray buffer;
    QTimer deadline, keepalive;
    std::unique_ptr<CdRom> cd;
    void openChannel();
    void ready();
    void consume();
    void send(const QByteArray& bytes);
    void stop(const QString& reason);
    void sendMegaRac(const QByteArray& packet);
    void receiveMegaRac(const QByteArray& bytes);
    void handleMegaRac(QByteArrayView packet);
    void detachMegaRac();
};

}   // namespace aten
