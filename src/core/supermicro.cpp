#include "certificatechain.h"
#include "session.h"

#include <QJsonDocument>
#include <QNetworkCookie>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSslConfiguration>
#include <QWebSocket>
#include <QWebSocketHandshakeOptions>

namespace aten {

void Session::handleRedfish(
    const QByteArray& body,
    WebStep step,
    QNetworkReply* response)
{
    const QString sessions = "/redfish/v1/SessionService/Sessions";
    if (step == WebStep::RedfishViewer) {
        // The firmware embeds a single-use ticket in the HTML5 viewer.
        static const QRegularExpression entry(
            R"re(<input\b[^>]*\bid="entry_value"\s+value="([A-Za-z0-9+/=]{24})")re");
        const auto match = entry.match(QString::fromUtf8(body));
        if (!match.hasMatch()) {
            throw Error("Supermicro viewer did not provide a console ticket");
        }
        launch.user = match.captured(1);
        connectSupermicro(response->sslConfiguration());
        return;
    }
    const auto json = QJsonDocument::fromJson(body).object();
    if (step == WebStep::RedfishRoot) {
        if (json["Vendor"].toString() != "Supermicro" ||
            json["Links"]
                    .toObject()["Sessions"]
                    .toObject()["@odata.id"]
                    .toString() != sessions)
        {
            throw Error(
                "BMC login failed (HTTP 400). No Supermicro Redfish service "
                "found");
        }
        if (!consoleTrust.isEmpty()) {
            throw Error(
                "Console endpoint changed. Review the saved profile's trusted "
                "console certificate.");
        }
        const QJsonObject auth{
            {"UserName", launch.user},
            {"Password", launch.password}};
        launch.user.clear();
        launch.password.clear();
        setStatus("Logging in to Supermicro Redfish…");
        requestWeb(
            sessions,
            QJsonDocument(auth).toJson(QJsonDocument::Compact),
            WebStep::RedfishLogin);
    } else if (step == WebStep::RedfishLogin) {
        const auto token = response->rawHeader("X-Auth-Token");
        const auto id = json["Id"].toString();
        static const QRegularExpression validId(R"(\A[0-9]{1,10}\z)");
        if (token.isEmpty() || token.contains('\r') || token.contains('\n') ||
            !validId.match(id).hasMatch())
        {
            throw Error("Supermicro did not create a Redfish session");
        }
        redfishToken = token;
        redfishSession = sessions + "/" + id;
        webAuthenticated = true;
        if (json["Oem"]
                .toObject()["Supermicro"]
                .toObject()["TwoFAEnabled"]
                .toBool())
        {
            throw Error(
                "Supermicro two-factor authentication is not supported");
        }
        setStatus("Requesting Supermicro iKVM viewer…");
        requestWeb(
            "/redfish/v1/Managers/1/Oem/Supermicro/IKVM",
            {},
            WebStep::RedfishKvm);
    } else {
        const auto uri = json["URI"].toString();
        static const QRegularExpression viewer(
            R"(\A/redfish/[A-Za-z0-9_-]{1,128}\.IKVM\z)");
        if (json["Current interface"].toString() != "HTML 5" ||
            !viewer.match(uri).hasMatch())
        {
            throw Error("Supermicro did not return a local HTML5 iKVM viewer");
        }
        requestWeb(uri, {}, WebStep::RedfishViewer);
    }
}

void Session::connectSupermicro(const QSslConfiguration& ssl)
{
    auto url = baseUrl;
    url.setPath("/");
    url.setScheme("wss");
    QNetworkRequest request(url);
    request.setSslConfiguration(ssl);
    for (const auto& cookie: web.cookieJar()->cookiesForUrl(baseUrl)) {
        if (cookie.name() == "SID") {
            request.setRawHeader(
                "Cookie",
                cookie.toRawForm(QNetworkCookie::NameAndValueOnly));
            break;
        }
    }
    auto origin = baseUrl;
    if (origin.port() == 443) {
        origin.setPort(-1);
    }
    supermicroTicket = launch.user.toLatin1();
    supermicroMedia = request;
    url.setPath("/vm");
    supermicroMedia.setUrl(url);
    supermicroMedia.setRawHeader("Origin", origin.toEncoded());
    mediaLaunch.host = baseUrl.host();
    mediaLaunch.port = baseUrl.port(443);
    phase = Phase::Connecting;
    decoder = std::make_unique<Decoder>();
    setStatus("Connecting to Supermicro iKVM…");
    supermicro = new QWebSocket(
        origin.toString(QUrl::FullyEncoded),
        QWebSocketProtocol::VersionLatest,
        this);
    supermicro->setMaxAllowedIncomingMessageSize(MaxPacket + 4096);
    supermicro->setMaxAllowedIncomingFrameSize(
        supermicro->maxAllowedIncomingMessageSize());
    connect(
        supermicro,
        &QWebSocket::sslErrors,
        this,
        [this](const QList<QSslError>& errors)
        {
            if (allowUntrusted ||
                (CertificateChain::missingIssuerOnly(errors) &&
                 CertificateChain::verify(
                     CertificateChain::cached(
                         supermicro->sslConfiguration().peerCertificateChain()),
                     baseUrl.host())))
            {
                supermicro->ignoreSslErrors(errors);
            }
        });
    connect(
        supermicro,
        &QWebSocket::connected,
        this,
        [this]
        {
            supermicroMedia.setSslConfiguration(supermicro->sslConfiguration());
            phase = Phase::Banner;
            setStatus("Authenticating Supermicro console…");
        });
    connect(
        supermicro,
        &QWebSocket::textMessageReceived,
        this,
        [this] { fail("Supermicro iKVM requires a binary WebSocket"); });
    connect(
        supermicro,
        &QWebSocket::binaryMessageReceived,
        this,
        [this](const QByteArray& bytes)
        {
            buffer += bytes;
            process();
        });
    connect(
        supermicro,
        &QWebSocket::errorOccurred,
        this,
        [this](QAbstractSocket::SocketError error)
        {
            fail(
                "Supermicro console connection failed: " +
                    supermicro->errorString(),
                error != QAbstractSocket::SslHandshakeFailedError);
        });
    connect(
        supermicro,
        &QWebSocket::disconnected,
        this,
        [this] { fail("Supermicro console disconnected", true); });
    QWebSocketHandshakeOptions options;
    options.setSubprotocols({"binary"});
    deadline.start(15000);
    supermicro->open(request, options);
}
}   // namespace aten
