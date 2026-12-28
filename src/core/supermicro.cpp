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
#include <QXmlStreamReader>

namespace aten {

QByteArray Session::cgiToken(const QByteArray& body)
{
    static const QRegularExpression re(
        R"re(SmcCsrfInsert\s*\(\s*["']CSRF_TOKEN["']\s*,\s*["']([^"'\r\n]{1,256})["'])re",
        QRegularExpression::CaseInsensitiveOption);
    return re.match(QString::fromUtf8(body)).captured(1).toLatin1();
}

void Session::guardSupermicroReply(QNetworkReply* response)
{
    connect(
        response,
        &QNetworkReply::sslErrors,
        this,
        [this, response, epoch = generation](const QList<QSslError>&)
        {
            if (epoch != generation) {
                return;
            }
            const auto cert =
                supermicroMedia.sslConfiguration().peerCertificate();
            if (!cert.isNull() &&
                response->sslConfiguration().peerCertificate() == cert)
            {
                response->ignoreSslErrors();
            }
        });
    connect(
        response,
        &QNetworkReply::readyRead,
        response,
        [response]
        {
            if (response->bytesAvailable() > 1024LL * 1024) {
                response->abort();
            }
        });
}

static std::optional<bool> sharedIsoMounted(const QByteArray& body)
{
    QXmlStreamReader xml(body);
    if (!xml.readNextStartElement() || xml.name() != u"VM" ||
        !xml.readNextStartElement() || xml.name() != u"CODE" ||
        xml.attributes().value("NO") != u"1")
    {
        return std::nullopt;
    }
    const auto status = xml.attributes().value("STATUS").toString();
    while (!xml.atEnd()) {
        xml.readNext();
    }
    if (xml.hasError() || (status != "0" && status != "1")) {
        return std::nullopt;
    }
    return status == "1";
}

// X11's CGI viewer has no local ISO transport. The BMC owns this mount
// and keeps it after logout. Never replace its share or its credentials.
void Session::setSharedIsoMounted(bool mount)
{
    if (!sharedIsoControls() || changingSharedIso) {
        return;
    }
    changingSharedIso = true;
    sharedIsoMessage = mount ? "Mounting BMC share…" : "Ejecting BMC share…";
    sharedIsoRequest(mount, 0);
    emit stateChanged();
}

void Session::sharedIsoRequest(bool mount, int attempt)
{
    QNetworkRequest req(baseUrl.resolved(QUrl("/cgi/op.cgi")));
    req.setAttribute(
        QNetworkRequest::RedirectPolicyAttribute,
        QNetworkRequest::ManualRedirectPolicy);
    req.setHeader(
        QNetworkRequest::ContentTypeHeader,
        "application/x-www-form-urlencoded");
    req.setRawHeader("Referer", baseUrl.toEncoded());
    req.setRawHeader("CSRF_TOKEN", sharedIsoCsrf);
    req.setRawHeader("X-Requested-With", "XMLHttpRequest");
    req.setTransferTimeout(15000);
    const QByteArray command = attempt ? "op=vm_status"
                               : mount ? "op=mount_iso"
                                       : "op=umount_iso";
    auto* response = web.post(req, command);
    guardSupermicroReply(response);
    connect(
        response,
        &QNetworkReply::finished,
        this,
        [this, response, mount, attempt, epoch = generation]
        {
            response->deleteLater();
            if (epoch != generation) {
                return;
            }
            bool confirmed = false;
            bool poll = false;
            if (response->error() == QNetworkReply::NoError &&
                response->attribute(QNetworkRequest::HttpStatusCodeAttribute)
                        .toInt() == 200)
            {
                const auto body = response->readAll().trimmed();
                if (!attempt) {
                    // VMCOMCODE only acknowledges the request, even on a failed
                    // mount.
                    poll = body == "VMCOMCODE=001";
                } else {
                    const auto state = sharedIsoMounted(body);
                    confirmed = state == mount;
                    poll = state.has_value() && !confirmed && attempt < 12;
                }
            }
            if (poll) {
                QTimer::singleShot(
                    500,
                    this,
                    [this, epoch, mount, attempt]
                    {
                        if (epoch == generation && sharedIsoControls()) {
                            sharedIsoRequest(mount, attempt + 1);
                        }
                    });
                return;
            }
            changingSharedIso = false;
            sharedIsoMessage =
                confirmed ? (mount ? "BMC share mounted" : "BMC share ejected")
                          : "Could not confirm CD-ROM state. Check the BMC "
                            "share settings.";
            emit diagnostic(sharedIsoMessage);
            emit stateChanged();
        });
}

void Session::handleRedfish(
    const QByteArray& body,
    WebStep step,
    QNetworkReply* response)
{
    const QString sessions = "/redfish/v1/SessionService/Sessions";
    if (step == WebStep::RedfishViewer) {
        if (openBmc) {
            if (!body.contains(
                    "id=\"noVNC_setting_path\" type=\"text\" "
                    "value=\"page/kvm/0\""))
            {
                throw Error("Invalid OpenBMC viewer");
            }
            connectSupermicro(response->sslConfiguration());
            return;
        }
        // The firmware embeds a single-use ticket in the HTML5 viewer.
        static const QRegularExpression entry(
            R"re(<input\b[^>]*\bid="entry_value"\s+value="([A-Za-z0-9+/=]{24})")re");
        const auto match = entry.match(QString::fromUtf8(body));
        if (!match.hasMatch()) {
            throw Error("Supermicro viewer did not provide a console ticket");
        }
        if (redfishSession.isEmpty()) {
            sharedIsoCsrf = cgiToken(body);
            sharedIsoMessage = "Use the CD-ROM image configured on the BMC";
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
        static const QRegularExpression validId(R"(\A[A-Za-z0-9]{1,10}\z)");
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
        static const QRegularExpression openViewer(
            R"(\A/ikvm\?sess=[A-Za-z0-9]{10}\z)");
        openBmc = openViewer.match(uri).hasMatch();
        if (json["Current interface"].toString() != "HTML 5" ||
            (!openBmc && !viewer.match(uri).hasMatch()))
        {
            throw Error("Supermicro did not return a local HTML5 iKVM viewer");
        }
        requestWeb(uri, {}, WebStep::RedfishViewer);
    }
}

void Session::connectSupermicro(const QSslConfiguration& ssl)
{
    auto url = baseUrl;
    url.setPath(openBmc ? "/page/kvm/0" : "/");
    url.setScheme("wss");
    QNetworkRequest request(url);
    request.setSslConfiguration(ssl);
    QByteArrayList cookies;
    bool viewerSession = false;
    for (const auto& cookie: web.cookieJar()->cookiesForUrl(baseUrl)) {
        const auto name = cookie.name();
        if (openBmc ? (name == "SESSION" || name == "XSRF-TOKEN" ||
                       name == "IKVM-SESS")
                    : name == "SID")
        {
            cookies.append(cookie.toRawForm(QNetworkCookie::NameAndValueOnly));
            viewerSession |= name == "IKVM-SESS" && !cookie.value().isEmpty();
        }
    }
    if (openBmc && !viewerSession) {
        throw Error("Missing OpenBMC viewer session");
    }
    if (!cookies.isEmpty()) {
        request.setRawHeader("Cookie", cookies.join("; "));
    }
    auto origin = baseUrl;
    if (origin.port() == 443) {
        origin.setPort(-1);
    }
    supermicroTicket = launch.user.toLatin1();
    supermicroMedia = request;
    url.setPath(openBmc ? "/page/vm/0/0" : "/vm");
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
    if (!openBmc) {
        options.setSubprotocols({"binary"});
    }
    deadline.start(15000);
    supermicro->open(request, options);
}
}   // namespace aten
