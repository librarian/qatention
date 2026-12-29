#pragma once
#include "decoder.h"
#include "protocol.h"
#include "videotrace.h"

#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QSslSocket>
#include <QTimer>
#include <QVariantMap>

#include <functional>
#include <optional>

class QWebSocket;

namespace aten {
class MegaRac;
class Media;

class Session: public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
    Q_PROPERTY(
        bool displayPreferencesAvailable READ displayPreferencesAvailable NOTIFY
            stateChanged)
    Q_PROPERTY(bool atenControls READ atenControls NOTIFY stateChanged)
    Q_PROPERTY(bool powerControls READ powerControls NOTIFY stateChanged)
    Q_PROPERTY(bool mediaControls READ mediaControls NOTIFY stateChanged)
    Q_PROPERTY(
        bool sharedIsoControls READ sharedIsoControls NOTIFY stateChanged)
    Q_PROPERTY(bool sharedIsoBusy READ sharedIsoBusy NOTIFY stateChanged)
    Q_PROPERTY(QString sharedIsoStatus READ sharedIsoStatus NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
public:
    explicit Session(QObject* parent = nullptr);
    ~Session() override;
    static void waitForShutdown(const QList<Session*>& sessions);
    void setKeepMedia(bool value);

    bool logoutPending() const
    {
        return activeLogouts > 0 || bool(deferredLogout);
    }

    bool busy() const
    {
        return phase != Phase::Idle;
    }

    bool connected() const
    {
        return phase == Phase::Messages;
    }

    bool canSendInput() const
    {
        return connected() && controlling;
    }

    bool displayPreferencesAvailable() const
    {
        return !connected() || atenControls();
    }

    bool atenControls() const
    {
        return connected() && !megaRac && !openBmc;
    }

    bool powerControls() const;
    bool mediaControls() const;

    bool sharedIsoControls() const
    {
        return connected() && !sharedIsoCsrf.isEmpty();
    }

    bool sharedIsoBusy() const
    {
        return changingSharedIso;
    }

    QString sharedIsoStatus() const
    {
        return sharedIsoMessage;
    }

    Q_INVOKABLE void setSharedIsoMounted(bool mount);

    bool supermicroConsole() const
    {
        return supermicro != nullptr;
    }

    bool webMedia() const
    {
        return megaRac || supermicro;
    }

    void mountMedia(Media& media, const QString& path);
    void probeMedia(Media& media);

    QString status() const
    {
        return statusText;
    }

    Q_INVOKABLE void open(const QVariantMap& options);
    Q_INVOKABLE void close();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void releaseInput();
    Q_INVOKABLE void ctrlAltDelete();
    void key(quint32 usage, bool down);

    Launch mediaEndpoint() const
    {
        return mediaLaunch;
    }

    QSslCertificate mediaTrustedCertificate() const;

    bool untrustedAllowed() const
    {
        return allowUntrusted;
    }

    void power(int command);
    void hotplug();
    void combo(const QList<quint32>& keys);
    void setDisplay(int quality, int mode);
    void setAutoReconnect(bool enabled, const QVariantMap& options);
    void setStreaming(bool active, int interval, int fullSeconds);
    void setDuplicateEndpoint(bool duplicate);
    bool startVideoTrace(const QString& path);
    void stopVideoTrace();
    QString information() const;

    QStringList users() const
    {
        return sessionUsers;
    }

    int hostPower() const
    {
        return powerState;
    }

    void pointer(int x, int y, int buttons);
signals:
    void logoutResult(int httpStatus, bool succeeded);
    void logoutsFinished();
    void consoleCertificateUntrusted(
        const QString& host,
        quint16 port,
        const QSslCertificate& certificate);
    void videoPacket(const QByteArray& packet, quint32 encoding);
    void diagnostic(const QString& message);
    void powerResult(const QString& message, bool accepted);
    void unsupportedFrame(const QByteArray& packet);
    void stateChanged();
    void frameReady(const QImage& image, bool provisional = false);
    void clearFrame();

private:
    static constexpr qsizetype MaxPacket = 32LL * 1024 * 1024;
    VideoTrace videoTrace;
    enum class Phase
    {
        Idle,
        Reconnecting,
        Web,
        Connecting,
        Banner,
        Security,
        Challenge,
        Auth,
        Init,
        Messages
    };
    bool keepMedia = false;
    int activeLogouts = 0;
    std::function<void()> deferredLogout;
    Phase phase = Phase::Idle;
    QString statusText = "Disconnected", tlsFailure;
    QPointer<QSslSocket> socket;
    QWebSocket* supermicro = nullptr;
    QByteArray redfishToken, supermicroTicket;
    QNetworkRequest supermicroMedia;
    QString redfishSession;
    QPointer<QNetworkReply> reply;
    QPointer<QObject> issuerFetch;
    MegaRac* megaRac = nullptr;
    QByteArray megaRacCsrf, megaRacMediaToken;
    QNetworkRequest megaRacMediaRequest;
    QNetworkAccessManager web;
    QTimer deadline, heartbeat, nextFrame, retry;
    QVariantMap reconnectOptions, consoleTrust;
    QSslCertificate consoleCandidate;
    bool established = false;
    int retryCount = 0;
    QElapsedTimer received, fullFrame, frameRequested;
    QByteArray buffer;
    Launch launch, mediaLaunch;
    QStringList sessionUsers, userBurst;
    int powerState = -1, quality = 11, imageMode = 0, fullSeconds = 5;
    bool streaming = true;
    bool duplicateEndpoint = false;
    quint64 videoBytes = 0, frames = 0;
    quint64 requests = 0, fullRequests = 0, updates = 0, keyEvents = 0,
            pointerEvents = 0, rejectedInput = 0;
    QElapsedTimer uptime, powerPoll;
    std::unique_ptr<Decoder> decoder;
    QUrl baseUrl;
    bool allowUntrusted = false, switchJava = false, controlling = true,
         pending = false, forceFull = false;
    bool closing = false, webAuthenticated = false;
    QVariantMap clientOptions;
    bool triedLegacy = false;
    bool openBmc = false;
    bool pollingPower = false;
    bool changingSharedIso = false;
    QByteArray sharedIsoCsrf;
    QString sharedIsoMessage;
    void sharedIsoRequest(bool mount, int attempt);
    void guardSupermicroReply(QNetworkReply* response);
    static QByteArray cgiToken(const QByteArray& body);
    bool consumeOpenBmc();
    void openBmcPower(int command = -1);
    void sendKey(quint32 usage, bool down);
    void sendPointer(int mask);
    std::optional<QSsl::AlertType> peerAlert;
    quint64 generation = 0;
    QSet<quint32> held;
    QPoint lastPointer;
    int buttons = 0, frameInterval = 100;
    void reportTlsErrors(
        const QString& endpoint,
        const QList<QSslError>& errors);
    void setStatus(const QString& text);
    void fail(const QString& text, bool transient = false);
    void resetTransport();
    void startAttempt(const QVariantMap& options);
    void connectKvm();
    void retryWithLegacyIdentity();
    void process();
    bool consumeMessage();
    void send(const QByteArray& bytes);
    void requestFrame();
    enum class WebStep
    {
        Login,
        ConsoleMenu,
        ConfigureJava,
        Launch,
        MegaRacLogin,
        MegaRacConfig,
        RedfishRoot,
        RedfishLogin,
        RedfishKvm,
        RedfishViewer
    };
    void requestWeb(
        const QString& path,
        const QByteArray& body,
        WebStep step,
        const QByteArray& csrf = {},
        bool chainRetried = false);
    void handleWeb(const QByteArray& body, WebStep step);
    void handleRedfish(
        const QByteArray& body,
        WebStep step,
        QNetworkReply* response);
    void connectSupermicro(const QSslConfiguration& ssl);
    void connectMegaRac(
        const QJsonObject& config,
        const QSslConfiguration& ssl);
};
}   // namespace aten
