#include "session.h"

#include "certificatechain.h"
#include "media.h"
#include "megarac.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkCookie>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSslConfiguration>
#include <QSslKey>
#include <QUrlQuery>

#include <algorithm>

static void initCertificateResource()
{
    Q_INIT_RESOURCE(vendor_certificate);
}

namespace aten {

Session::Session(QObject* parent)
    : QObject(parent)
{
    initCertificateResource();
    retry.setSingleShot(true);
    connect(
        &retry,
        &QTimer::timeout,
        this,
        [this] { startAttempt(reconnectOptions); });
    deadline.setSingleShot(true);
    nextFrame.setSingleShot(true);
    connect(
        &deadline,
        &QTimer::timeout,
        this,
        [this] { fail("Connection or handshake timed out", true); });
    connect(&nextFrame, &QTimer::timeout, this, &Session::requestFrame);
    heartbeat.setInterval(3000);
    connect(
        &heartbeat,
        &QTimer::timeout,
        this,
        [this]
        {
            if (!connected()) {
                return;
            }
            emit diagnostic(QString(
                                "Pipeline: requests=%1 full=%2 replies=%3 "
                                "decoded=%4 pending=%5 streaming=%6 "
                                "keys=%7 pointers=%8 rejectedInput=%9")
                                .arg(requests)
                                .arg(fullRequests)
                                .arg(updates)
                                .arg(frames)
                                .arg(pending)
                                .arg(streaming)
                                .arg(keyEvents)
                                .arg(pointerEvents)
                                .arg(rejectedInput));
            if (videoTrace.active()) {
                videoTrace.record(
                    {{"type", "input-counts"},
                     {"keys", double(keyEvents)},
                     {"pointers", double(pointerEvents)}});
            }
            if (openBmc) {
                if (powerPoll.elapsed() >= 5000) {
                    openBmcPower();
                }
                requestFrame();
                return;
            }
            if (received.elapsed() > 60000) {
                fail("BMC stopped responding", true);
                return;
            }
            if (megaRac) {
                if (powerPoll.elapsed() >= 10000) {
                    megaRac->queryPower();
                    powerPoll.restart();
                }
                return;
            }
            send(consoleHeartbeat());
            if (powerPoll.elapsed() >= 10000) {
                send(QByteArray(1, 0x37));
                powerPoll.restart();
            }
            // Other replies can keep the connection alive while an incremental
            // video request remains unanswered. Check the video deadline
            // independently.
            requestFrame();
        });
}

void Session::reportTlsErrors(
    const QString& endpoint,
    const QList<QSslError>& errors)
{
    QStringList details;
    for (const auto& error: errors) {
        details.append(error.errorString());
        const auto cert = error.certificate();
        emit diagnostic(
            endpoint + " TLS: " + error.errorString() + "; subject=" +
            cert.subjectInfo(QSslCertificate::CommonName).join(",") +
            "; issuer=" +
            cert.issuerInfo(QSslCertificate::CommonName).join(",") +
            "; SHA256=" +
            QString::fromLatin1(
                cert.digest(QCryptographicHash::Sha256).toHex()));
    }
    tlsFailure =
        endpoint + " certificate validation failed: " + details.join("; ");
}

void Session::setStatus(const QString& text)
{
    if (statusText == text) {
        return;
    }
    statusText = text;
    emit diagnostic(text);
    emit stateChanged();
}

void Session::close()
{
    retry.stop();
    reconnectOptions.clear();
    clientOptions.clear();
    established = false;
    retryCount = 0;
    resetTransport();
    mediaLaunch = {};
}

void Session::resetTransport()
{
    if (closing) {
        return;
    }
    QScopedValueRollback guard(closing, true);
    releaseInput();
    ++generation;
    delete issuerFetch;
    issuerFetch = nullptr;
    deadline.stop();
    heartbeat.stop();
    nextFrame.stop();
    if (reply) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
        reply = nullptr;
    }
    if (socket) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
        socket = nullptr;
    }
    if (megaRac) {
        megaRac->disconnect(this);
        megaRac->close();
        megaRac->deleteLater();
        megaRac = nullptr;
    }
    if (supermicro) {
        supermicro->disconnect(this);
        supermicro->close();
        supermicro->deleteLater();
        supermicro = nullptr;
    }
    if (webAuthenticated) {
        const auto cookies = web.cookieJar()->cookiesForUrl(baseUrl);
        const auto url = baseUrl;
        const auto csrf = megaRacCsrf;
        const bool trust = csrf.isEmpty() && allowUntrusted;
        const QPointer<Session> owner(this);
        auto logout = [cookies,
                       url,
                       trust,
                       owner,
                       csrf,
                       token = redfishToken,
                       session = redfishSession]
        {
            // Survive closing a tab long enough to finish its bounded logout
            // request.
            auto* manager =
                new QNetworkAccessManager(QCoreApplication::instance());
            auto* jar = new QNetworkCookieJar(manager);
            jar->setCookiesFromUrl(cookies, url);
            manager->setCookieJar(jar);
            const auto path = !session.isEmpty() ? session
                              : csrf.isEmpty()   ? QString("/cgi/logout.cgi")
                                                 : QString("/api/session");
            QNetworkRequest request(url.resolved(QUrl(path)));
            request.setTransferTimeout(3000);
            if (!csrf.isEmpty() || !token.isEmpty()) {
                request.setAttribute(
                    QNetworkRequest::RedirectPolicyAttribute,
                    QNetworkRequest::ManualRedirectPolicy);
                if (!token.isEmpty()) {
                    request.setRawHeader("X-Auth-Token", token);
                } else {
                    request.setRawHeader("X-CSRFTOKEN", csrf);
                }
            }
            auto* networkReply = csrf.isEmpty() && token.isEmpty()
                                     ? manager->get(request)
                                     : manager->deleteResource(request);
            // An absolute bound also covers a peer that trickles response
            // bytes.
            QTimer::singleShot(3000, networkReply, &QNetworkReply::abort);
            if (owner) {
                ++owner->activeLogouts;
                QObject::connect(
                    networkReply,
                    &QNetworkReply::finished,
                    owner,
                    [owner, networkReply]
                    {
                        const int status =
                            networkReply
                                ->attribute(
                                    QNetworkRequest::HttpStatusCodeAttribute)
                                .toInt();
                        emit owner->logoutResult(
                            status,
                            networkReply->error() == QNetworkReply::NoError &&
                                status >= 200 && status < 300);
                        if (!owner) {
                            return;
                        }
                        --owner->activeLogouts;
                        if (!owner->logoutPending()) {
                            emit owner->logoutsFinished();
                        }
                    });
            }
            QObject::connect(
                networkReply,
                &QNetworkReply::sslErrors,
                manager,
                [networkReply, trust](const QList<QSslError>& errors)
                {
                    if (trust || (CertificateChain::missingIssuerOnly(errors) &&
                                  CertificateChain::verify(
                                      CertificateChain::cached(
                                          networkReply->sslConfiguration()
                                              .peerCertificateChain()),
                                      networkReply->url().host())))
                    {
                        networkReply->ignoreSslErrors(errors);
                    }
                });
            QObject::connect(
                networkReply,
                &QNetworkReply::finished,
                manager,
                &QObject::deleteLater);
        };
        // The ISO belongs to the first login. Subsequent console reconnects
        // get independent web sessions and must release them normally.
        if (keepMedia && !deferredLogout) {
            deferredLogout = logout;
        } else {
            logout();
        }
        webAuthenticated = false;
    }
    web.setCookieJar(new QNetworkCookieJar(&web));
    redfishToken.clear();
    triedLegacy = false;
    openBmc = false;
    pollingPower = false;
    changingSharedIso = false;
    sharedIsoCsrf.clear();
    sharedIsoMessage.clear();
    supermicroTicket.clear();
    supermicroMedia = {};
    redfishSession.clear();
    megaRacCsrf.clear();
    megaRacMediaToken.clear();
    megaRacMediaRequest = {};
    powerState = -1;
    tlsFailure.clear();
    consoleCandidate = QSslCertificate();
    buffer.clear();
    launch = {};
    sessionUsers.clear();
    userBurst.clear();
    decoder.reset();
    pending = false;
    forceFull = false;
    controlling = true;
    if (videoTrace.active()) {
        videoTrace.record({{"type", "reset"}});
    }
    requests = fullRequests = updates = keyEvents = pointerEvents =
        rejectedInput = 0;
    phase = Phase::Idle;
    emit clearFrame();
    setStatus("Disconnected");
}

void Session::fail(const QString& text, bool transient)
{
    if (closing) {
        return;
    }
    if (transient && established && !reconnectOptions.isEmpty() &&
        retryCount < 30)
    {
        resetTransport();
        const int seconds = ++retryCount <= 5 ? 5 : 30;
        phase = Phase::Reconnecting;
        setStatus(
            text +
            QString(" — reconnect %1/30 in %2 seconds (Disconnect cancels)")
                .arg(retryCount)
                .arg(seconds));
        retry.start(seconds * 1000);
    } else {
        close();
        setStatus(text);
    }
}

void Session::open(const QVariantMap& options)
{
    close();
    emit diagnostic("TLS backend: " + QSslSocket::activeBackend());
    if (options.value("autoArm", true).toBool() &&
        options.value("autoReconnect", true).toBool())
    {
        reconnectOptions = options;
    }
    startAttempt(options);
}

void Session::startAttempt(const QVariantMap& options)
{
    try {
        clientOptions.clear();
        for (const auto* key:
             {"clientMode", "clientFile", "clientKeyFile", "clientIdentity"})
        {
            if (options.contains(key)) {
                clientOptions.insert(key, options.value(key));
            }
        }
        consoleTrust = options.value("consoleTrust").toMap();
        allowUntrusted = options.value("allowUntrusted", true).toBool();
        switchJava = options.value("switchJava").toBool();
        // Streaming cadence is controlled by the View menu and survives
        // reconnects.
        launch.host = options.value("host").toString().trimmed();
        if (launch.host.contains("://")) {
            launch.host = QUrl(launch.host).host();
        } else {
            if (launch.host.contains('/')) {
                launch.host = launch.host.section('/', 0, 0);
            }
            if (launch.host.contains('@')) {
                launch.host = launch.host.section('@', -1);
            }
            if (launch.host.startsWith('[')) {
                launch.host = launch.host.section(']', 0, 0).mid(1);
            } else if (launch.host.count(':') == 1) {
                launch.host = launch.host.section(':', 0, 0);
            }
        }
        if (launch.host.isEmpty() || launch.host.contains('/') ||
            launch.host.contains('@'))
        {
            throw Error("Enter a BMC hostname or IP address");
        }
        launch.user = options.value("user").toString();
        launch.password = options.value("password").toString();
        if (launch.user.isEmpty() || launch.password.isEmpty()) {
            throw Error("Enter credentials");
        }
        if (options.value("autoArm", true).toBool()) {
            phase = Phase::Web;
            baseUrl = QUrl();
            baseUrl.setScheme(
                options.value("http", false).toBool() ? "http" : "https");
            baseUrl.setHost(launch.host);
            auto webPort = options.value("webPort", 443).toInt();
            if (webPort < 1 || webPort > 65535) {
                throw Error("Invalid HTTPS port");
            }
            baseUrl.setPort(webPort);
            // QUrlQuery leaves '+' literal; form-urlencoded servers interpret
            // that as a space.
            QByteArray body =
                "name=" + QUrl::toPercentEncoding(launch.user) +
                "&pwd=" + QUrl::toPercentEncoding(launch.password);
            setStatus("Logging in to BMC…");
            requestWeb("/cgi/login.cgi", body, WebStep::Login);
        } else {
            auto port = options.value("port", 5900).toInt();
            if (port < 1 || port > 65535) {
                throw Error("Invalid KVM port");
            }
            launch.mediaPort = quint16(
                qBound(1, options.value("mediaPort", 623).toInt(), 65535));
            launch.port = quint16(port);
            launch.tls = options.value("tls", true).toBool();
            credentials(launch.user, launch.password);
            connectKvm();
        }
    } catch (const std::exception& e) {
        fail(QString::fromUtf8(e.what()));
    }
}

void Session::requestWeb(
    const QString& path,
    const QByteArray& body,
    WebStep step,
    const QByteArray& csrf,
    bool chainRetried)
{
    tlsFailure.clear();
    emit diagnostic(QString("HTTPS request step %1 to %2:%3: %4")
                        .arg(int(step))
                        .arg(baseUrl.host())
                        .arg(baseUrl.port())
                        .arg(
                            step == WebStep::RedfishViewer
                                ? QString("iKVM viewer")
                                : path));
    QNetworkRequest request(baseUrl.resolved(QUrl(path)));
    request.setHeader(
        QNetworkRequest::UserAgentHeader,
        "Mozilla/5.0 QATENtion");
    request.setRawHeader("Referer", baseUrl.toEncoded());
    request.setAttribute(
        QNetworkRequest::RedirectPolicyAttribute,
        step >= WebStep::RedfishRoot
            ? QNetworkRequest::ManualRedirectPolicy
            : QNetworkRequest::SameOriginRedirectPolicy);
    if (!redfishToken.isEmpty()) {
        request.setRawHeader("X-Auth-Token", redfishToken);
    }
    request.setTransferTimeout(15000);
    auto ssl = request.sslConfiguration();
    ssl.setProtocol(QSsl::TlsV1_2OrLater);
    request.setSslConfiguration(ssl);
    if (!csrf.isEmpty()) {
        request.setRawHeader(
            step == WebStep::MegaRacConfig ? "X-CSRFTOKEN" : "CSRF_TOKEN",
            csrf);
    }
    if (!body.isEmpty()) {
        request.setHeader(
            QNetworkRequest::ContentTypeHeader,
            step == WebStep::RedfishLogin
                ? "application/json"
                : "application/x-www-form-urlencoded");
    }
    auto* networkReply =
        body.isEmpty() ? web.get(request) : web.post(request, body);
    reply = networkReply;
    const auto epoch = generation;
    auto missingChain = std::make_shared<QList<QSslCertificate>>();
    connect(
        networkReply,
        &QNetworkReply::sslErrors,
        this,
        [this, networkReply, missingChain, step](const QList<QSslError>& errors)
        {
            reportTlsErrors("HTTPS", errors);
            if (allowUntrusted && step != WebStep::MegaRacLogin &&
                step != WebStep::MegaRacConfig)
            {
                networkReply->ignoreSslErrors();
                return;
            }
            if (!CertificateChain::missingIssuerOnly(errors)) {
                return;
            }
            const auto peer =
                networkReply->sslConfiguration().peerCertificateChain();
            if (CertificateChain::verify(
                    CertificateChain::cached(peer),
                    networkReply->url().host()))
            {
                emit diagnostic(
                    "HTTPS: peer chain verified using cached intermediates");
                networkReply->ignoreSslErrors(errors);
            } else {
                *missingChain = peer;
            }
        });
    connect(
        networkReply,
        &QNetworkReply::readyRead,
        this,
        [this, networkReply]
        {
            if (networkReply->bytesAvailable() > 1024LL * 1024) {
                fail("BMC web response is too large");
            }
        });
    connect(
        networkReply,
        &QNetworkReply::finished,
        this,
        [this,
         networkReply,
         step,
         epoch,
         path,
         body,
         csrf,
         chainRetried,
         missingChain]
        {
            if (epoch != generation) {
                networkReply->deleteLater();
                return;
            }
            reply = nullptr;
            networkReply->deleteLater();
            if (networkReply->error() ==
                    QNetworkReply::SslHandshakeFailedError &&
                !chainRetried && !missingChain->isEmpty())
            {
                // The TLS handshake failed before any HTTP credentials were
                // sent.
                issuerFetch = new QObject(this);
                CertificateChain::fetch(
                    issuerFetch,
                    *missingChain,
                    networkReply->url().host(),
                    [this, epoch](const QString& message)
                    {
                        if (epoch == generation) {
                            emit diagnostic(message);
                        }
                    },
                    [this, epoch, path, body, step, csrf](bool ok)
                    {
                        if (epoch != generation) {
                            return;
                        }
                        issuerFetch->deleteLater();
                        issuerFetch = nullptr;
                        if (ok) {
                            requestWeb(path, body, step, csrf, true);
                        } else {
                            const auto error = tlsFailure;
                            fail(error);
                        }
                    });
                return;
            }
            const int status =
                networkReply
                    ->attribute(QNetworkRequest::HttpStatusCodeAttribute)
                    .toInt();
            if (step == WebStep::Login && baseUrl.scheme() == "https" &&
                (status == 400 ||
                 (status == 401 && networkReply->peek(4096).contains(
                                       ".ResourceAtUriUnauthorized"))))
            {
                // Check the public service root before sending another login.
                web.setCookieJar(new QNetworkCookieJar(&web));
                requestWeb("/redfish/v1/", {}, WebStep::RedfishRoot);
                return;
            }
            if (step >= WebStep::RedfishRoot && status &&
                (status < 200 || status >= 300))
            {
                fail(QString("Supermicro Redfish request failed (HTTP %1)")
                         .arg(status));
                return;
            }
            if (step == WebStep::Login && baseUrl.scheme() == "https" &&
                status == 404)
            {
                if (!consoleTrust.isEmpty()) {
                    fail(
                        "Console endpoint changed. Review the saved profile's "
                        "trusted console certificate.");
                    return;
                }
                web.setCookieJar(new QNetworkCookieJar(&web));
                emit diagnostic(
                    "Legacy login endpoint unavailable; trying MegaRAC");
                const QByteArray form =
                    "username=" + QUrl::toPercentEncoding(launch.user) +
                    "&password=" + QUrl::toPercentEncoding(launch.password);
                launch.user.clear();
                launch.password.clear();
                requestWeb("/api/session", form, WebStep::MegaRacLogin);
                return;
            }
            if (networkReply->error() != QNetworkReply::NoError) {
                // An accepted certificate warning must not mask a later HTTP
                // error. Qt's error text can contain the single-use viewer URL.
                if (step == WebStep::RedfishViewer) {
                    fail("Failed to load the Supermicro console viewer");
                    return;
                }
                const auto message =
                    status >= 400 ? QString("BMC web request failed (HTTP %1)")
                                        .arg(status)
                    : networkReply->error() ==
                                QNetworkReply::SslHandshakeFailedError &&
                            !tlsFailure.isEmpty()
                        ? tlsFailure
                        : "BMC web request failed: " +
                              networkReply->errorString();
                fail(
                    message,
                    networkReply->error() ==
                            QNetworkReply::ConnectionRefusedError ||
                        networkReply->error() ==
                            QNetworkReply::RemoteHostClosedError ||
                        networkReply->error() ==
                            QNetworkReply::HostNotFoundError ||
                        networkReply->error() == QNetworkReply::TimeoutError ||
                        networkReply->error() ==
                            QNetworkReply::TemporaryNetworkFailureError);
                return;
            }
            tlsFailure.clear();
            auto responseBody = networkReply->readAll();
            emit diagnostic(QString("Web response step %1: %2 bytes")
                                .arg(int(step))
                                .arg(responseBody.size()));
            if (responseBody.size() > 1024LL * 1024) {
                fail("BMC web response is too large");
                return;
            }
            try {
                if (step >= WebStep::RedfishRoot) {
                    handleRedfish(responseBody, step, networkReply);
                } else if (step == WebStep::MegaRacConfig) {
                    connectMegaRac(
                        QJsonDocument::fromJson(responseBody).object(),
                        networkReply->sslConfiguration());
                } else {
                    handleWeb(responseBody, step);
                }
            } catch (const std::exception& e) {
                fail(QString::fromUtf8(e.what()));
            }
        });
}

void Session::handleWeb(const QByteArray& body, WebStep step)
{
    const QString jnlpPath =
        "/cgi/url_redirect.cgi?url_name=ikvm&url_type=jwsk";
    if (step == WebStep::MegaRacLogin) {
        const auto cookieList =
            web.cookieJar()->cookiesForUrl(baseUrl.resolved(QUrl("/kvm")));
        const auto hasSession = std::any_of(
            cookieList.cbegin(),
            cookieList.cend(),
            [](const QNetworkCookie& cookie)
            { return cookie.name() == "QSESSIONID"; });
        megaRacCsrf = QJsonDocument::fromJson(body)
                          .object()
                          .value("CSRFToken")
                          .toString()
                          .toUtf8();
        if (!hasSession || megaRacCsrf.isEmpty() ||
            megaRacCsrf.contains('\r') || megaRacCsrf.contains('\n'))
        {
            throw Error("MegaRAC login did not create a console session");
        }
        webAuthenticated = true;
        setStatus("Requesting MegaRAC console credentials…");
        requestWeb(
            "/api/settings/media/h5viewercfg",
            {},
            WebStep::MegaRacConfig,
            megaRacCsrf);
    } else if (step == WebStep::Login) {
        launch.user.clear();
        launch.password.clear();
        if (web.cookieJar()->cookiesForUrl(baseUrl).isEmpty()) {
            throw Error(
                "BMC did not create a login session; check credentials");
        }
        webAuthenticated = true;
        setStatus("Requesting console credentials…");
        if (switchJava) {
            requestWeb(
                "/cgi/url_redirect.cgi?url_name=topmenu",
                {},
                WebStep::ConsoleMenu);
        } else {
            requestWeb(jnlpPath, {}, WebStep::Launch);
        }
    } else if (step == WebStep::ConsoleMenu) {
        const auto token = cgiToken(body);
        if (!token.isEmpty()) {
            requestWeb(
                "/cgi/op.cgi",
                "op=remote_console&ikvm_setting=0",
                WebStep::ConfigureJava,
                token);
        } else {
            requestWeb(jnlpPath, {}, WebStep::Launch);
        }
    } else if (step == WebStep::ConfigureJava) {
        requestWeb(jnlpPath, {}, WebStep::Launch);
    } else {
        const auto originalHost = launch.host;
        launch = parseJnlp(body);
        // Use the endpoint explicitly chosen by the user (JNLP may contain an
        // unroutable address).
        launch.host = originalHost;
        connectKvm();
    }
}

void Session::connectMegaRac(
    const QJsonObject& config,
    const QSslConfiguration& ssl)
{
    if (config.value("kvm_service_status").toInt(1) == 0) {
        throw Error("MegaRAC console service is disabled");
    }
    if (config.value("token").toString().isEmpty() ||
        config.value("session").toString().isEmpty())
    {
        throw Error("MegaRAC returned incomplete console credentials");
    }
    const auto httpsUrl = baseUrl.resolved(QUrl("/kvm"));
    QByteArray cookies;
    for (const auto& cookie: web.cookieJar()->cookiesForUrl(httpsUrl)) {
        if (cookie.name() == "QSESSIONID") {
            cookies = cookie.toRawForm(QNetworkCookie::NameAndValueOnly);
            break;
        }
    }
    if (cookies.isEmpty()) {
        throw Error("MegaRAC session cookie is unavailable");
    }
    auto url = httpsUrl;
    url.setScheme("wss");
    QNetworkRequest request(url);
    auto configuration = ssl;
    configuration.setPeerVerifyMode(QSslSocket::VerifyPeer);
    // Use the TLS configuration of the authenticated HTTPS connection,
    // including its trust anchors. The WSS peer is the same origin.
    request.setSslConfiguration(configuration);
    request.setRawHeader("Cookie", cookies);
    // Older firmware omits kvm_num_cd and reports the shared CD drive count.
    const auto cdCount = config.contains("kvm_num_cd")
                             ? config.value("kvm_num_cd")
                             : config.value("num_cd");
    if (cdCount.toVariant().toInt() > 0) {
        megaRacMediaToken = config.value("token").toString().toLatin1();
        megaRacMediaRequest = request;
        auto mediaUrl = url;
        mediaUrl.setPath("/cd-server");
        megaRacMediaRequest.setUrl(mediaUrl);
    }
    auto origin = baseUrl;
    if (origin.port() == 443) {
        origin.setPort(-1);
    }
    // Each attempt gets a fresh socket and only uses it for this origin.
    const auto originText = origin.toString(QUrl::FullyEncoded);
    megaRacMediaRequest.setRawHeader("Origin", originText.toUtf8());
    megaRac = new MegaRac(originText, this);
    phase = Phase::Connecting;
    controlling = false;
    setStatus("Connecting to MegaRAC console…");
    connect(megaRac, &MegaRac::failed, this, &Session::fail);
    connect(
        megaRac,
        &MegaRac::powerState,
        this,
        [this](int state)
        {
            if (powerState != state) {
                powerState = state;
                const QString reported = state < 0    ? "unknown"
                                         : state == 0 ? "off"
                                                      : "on";
                emit diagnostic("MegaRAC host power: " + reported);
                emit stateChanged();
            }
        });
    connect(
        megaRac,
        &MegaRac::powerResult,
        this,
        [this](const QString& message)
        {
            emit diagnostic(message);
            emit powerResult(message);
        });
    connect(
        megaRac,
        &MegaRac::activity,
        this,
        [this]
        {
            if (connected()) {
                received.restart();
                retryCount = 0;
            }
        });
    connect(
        megaRac,
        &MegaRac::ready,
        this,
        [this](bool canControl)
        {
            if (!connected()) {
                phase = Phase::Messages;
                established = true;
                deadline.stop();
                uptime.start();
                powerPoll.start();
                received.start();
                heartbeat.start();
                frames = 0;
                megaRac->setStreaming(streaming);
            }
            controlling = canControl;
            setStatus(
                canControl ? "Connected — controlling (MegaRAC)"
                           : "Connected — view only (MegaRAC)");
        });
    connect(
        megaRac,
        &MegaRac::videoDecoded,
        this,
        [this](
            const QByteArray& data,
            bool chroma420,
            quint8 q,
            quint8 advanced,
            bool changed,
            const QImage& image)
        {
            if (!videoTrace.active()) {
                return;
            }
            // Wrap the assembled stream in the ASPEED header understood by
            // the existing trace player. Never record the WebSocket envelope.
            QByteArray packet(4, 0);
            packet[0] = char(q);
            packet[1] = char(advanced);
            put16(packet, 2, chroma420 ? 0x1a6 : 0x1bc);
            packet.append(data);
            if (!videoTrace.recordVideo(packet, 0x57, image, changed)) {
                emit diagnostic(
                    "Video trace stopped: size limit or write error");
            }
        });
    connect(
        megaRac,
        &MegaRac::frameReady,
        this,
        [this](const QImage& image)
        {
            if (image.isNull()) {
                emit clearFrame();
            } else {
                ++frames;
                if (streaming) {
                    emit frameReady(image);
                }
            }
        });
    deadline.start(15000);
    megaRac->open(request, config);
}

bool Session::powerControls() const
{
    return connected() && (!megaRac || megaRac->hasControl());
}

bool Session::mediaControls() const
{
    return connected() && !(supermicro && redfishSession.isEmpty()) &&
           (!megaRac ||
            (megaRac->hasControl() && !megaRacMediaToken.isEmpty()));
}

void Session::mountMedia(Media& media, const QString& path)
{
    if (!mediaControls()) {
        return;
    }
    if (openBmc) {
        media.mountOpenBmc(supermicroMedia, path);
    } else if (supermicro) {
        media.openSupermicro(supermicroMedia, supermicroTicket, path);
    } else if (megaRac) {
        media.mountMegaRac(megaRacMediaRequest, megaRacMediaToken, path);
    } else {
        media.mount(
            mediaEndpoint(),
            untrustedAllowed(),
            path,
            mediaTrustedCertificate());
    }
}

void Session::probeMedia(Media& media)
{
    if (!mediaControls() || openBmc) {
        return;
    }
    if (supermicro) {
        media.openSupermicro(supermicroMedia, supermicroTicket);
    } else if (atenControls()) {
        media.probe(
            mediaEndpoint(),
            untrustedAllowed(),
            mediaTrustedCertificate());
    }
}

QSslCertificate Session::mediaTrustedCertificate() const
{
    // Only transfer explicit trust from the authenticated console on this host.
    if (!connected() || !socket || !socket->isEncrypted() ||
        consoleTrust.isEmpty() ||
        mediaLaunch.host.compare(launch.host, Qt::CaseInsensitive) != 0)
    {
        return QSslCertificate();
    }
    return socket->peerCertificate();
}

void Session::retryWithLegacyIdentity()
{
    emit diagnostic(
        "BMC does not trust the current client certificate; trying the 2016 "
        "one");
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    socket = nullptr;
    // The BMC refused the handshake, so the one-time token is still unused.
    try {
        triedLegacy = true;
        launch.identity = loadClientIdentity({{"clientMode", "legacy"}});
        connectKvm();
    } catch (const std::exception& e) {
        fail(QString::fromUtf8(e.what()));
    }
}

void Session::connectKvm()
{
    if (launch.tls && launch.identity.certificate.isNull()) {
        launch.identity =
            clientOptions.value("clientIdentity").value<ClientIdentity>();
        if (launch.identity.certificate.isNull()) {
            launch.identity = loadClientIdentity(clientOptions);
        }
    }
    mediaLaunch = launch;
    tlsFailure.clear();
    emit diagnostic(QString("Console endpoint %1:%2, TLS=%3")
                        .arg(launch.host)
                        .arg(launch.port)
                        .arg(launch.tls));
    phase = Phase::Connecting;
    setStatus("Connecting to console…");
    decoder = std::make_unique<Decoder>();
    socket = new QSslSocket(this);
    socket->setReadBufferSize(MaxPacket + 4096);
    // Record the peer alert here and handle the failure in errorOccurred.
    peerAlert.reset();
    connect(
        socket,
        &QSslSocket::alertReceived,
        this,
        [this](QSsl::AlertLevel level, QSsl::AlertType type, const QString&)
        {
            if (level == QSsl::AlertLevel::Fatal) {
                peerAlert = type;
            }
        });
    connect(socket, &QSslSocket::readyRead, this, &Session::process);
    connect(
        socket,
        &QSslSocket::disconnected,
        this,
        [this]
        {
            if (busy()) {
                fail("BMC disconnected", true);
            }
        });
    connect(
        socket,
        &QSslSocket::errorOccurred,
        this,
        [this](QAbstractSocket::SocketError error)
        {
            if (!socket) {
                return;
            }
            const auto text = socket->errorString();
            if (error == QAbstractSocket::SslHandshakeFailedError &&
                tlsFailure.isEmpty())
            {
                auto received =
                    [&](QSsl::AlertType type, const QString& fallback)
                {
                    return peerAlert
                               ? *peerAlert == type
                               : text.contains(fallback, Qt::CaseInsensitive);
                };
                if (launch.identity.allowLegacyRetry &&
                    received(QSsl::AlertType::UnknownCa, "alert unknown ca"))
                {
                    retryWithLegacyIdentity();
                    return;
                }
                if (triedLegacy && webAuthenticated && consoleTrust.isEmpty() &&
                    baseUrl.scheme() == "https" && !switchJava &&
                    received(QSsl::AlertType::UnknownCa, "alert unknown ca"))
                {
                    // Newer X11 firmware rejects both bundled Java identities.
                    // Use the authenticated, same-origin HTML5 viewer instead.
                    socket->disconnect(this);
                    socket->abort();
                    socket->deleteLater();
                    socket = nullptr;
                    launch = {};
                    mediaLaunch = {};
                    setStatus("Requesting Supermicro iKVM viewer…");
                    requestWeb(
                        "/cgi/"
                        "url_redirect.cgi?url_name=man_ikvm_html5_bootstrap",
                        {},
                        WebStep::RedfishViewer);
                    return;
                }
                if (launch.identity.legacy &&
                    received(
                        QSsl::AlertType::CertificateExpired,
                        "alert certificate expired"))
                {
                    tlsFailure =
                        "The BMC rejected the legacy client certificate, which "
                        "expired on 2026-05-17. "
                        "Update the BMC firmware. Temporary alternatives: "
                        "disable time sync and set "
                        "the BMC clock within the certificate validity period "
                        "(incorrect timestamps), "
                        "or disable KVM SSL on a trusted network (unencrypted "
                        "traffic).";
                }
            }
            const auto candidate = consoleCandidate;
            const auto host = launch.host;
            const auto port = launch.port;
            fail(
                tlsFailure.isEmpty() ? "Console connection failed: " + text
                                     : tlsFailure,
                error != QAbstractSocket::SslHandshakeFailedError);
            if (error == QAbstractSocket::SslHandshakeFailedError &&
                !candidate.isNull())
            {
                emit consoleCertificateUntrusted(host, port, candidate);
            }
        });
    auto pinMatches = [this]
    {
        return consoleTrust.value("host").toString().compare(
                   launch.host,
                   Qt::CaseInsensitive) == 0 &&
               consoleTrust.value("port").toUInt() == launch.port &&
               consoleTrust.value("sha256").toString() ==
                   QString::fromLatin1(socket->peerCertificate()
                                           .digest(QCryptographicHash::Sha256)
                                           .toHex());
    };
    auto begin = [this, pinMatches]
    {
        if (!consoleTrust.isEmpty() && (!launch.tls || !pinMatches())) {
            fail(
                "Console certificate or endpoint changed. Connection blocked; "
                "review the saved profile's trusted console certificate.");
            return;
        }
        tlsFailure.clear();
        phase = Phase::Banner;
        deadline.start(15000);
        setStatus("Authenticating console…");
        process();
    };
    connect(
        socket,
        &QSslSocket::connected,
        this,
        [this, begin]
        {
            socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            if (!launch.tls) {
                begin();
            }
        });
    deadline.start(15000);
    if (launch.tls) {
        if (!QSslSocket::supportsSsl()) {
            throw Error("No TLS backend available");
        }
        configureClientTls(socket, launch.identity);
        connect(
            socket,
            &QSslSocket::sslErrors,
            this,
            [this, pinMatches](const QList<QSslError>& errors)
            {
                reportTlsErrors("Console", errors);
                if (!consoleTrust.isEmpty() && !pinMatches()) {
                    tlsFailure =
                        "Console certificate or endpoint changed. Connection "
                        "blocked; review the saved profile's trusted console "
                        "certificate.";
                    return;
                }
                if (consoleTrust.isEmpty() && allowUntrusted) {
                    socket->ignoreSslErrors();
                    return;
                }
                // Explicit pinning permits identity/trust errors, not expiry or
                // invalid signatures.
                for (const auto& error: errors) {
                    switch (error.error()) {
                        case QSslError::HostNameMismatch:
                        case QSslError::SelfSignedCertificate:
                        case QSslError::SelfSignedCertificateInChain:
                        case QSslError::UnableToGetIssuerCertificate:
                        case QSslError::UnableToGetLocalIssuerCertificate:
                        case QSslError::UnableToVerifyFirstCertificate:
                            break;
                        default:
                            return;
                    }
                }
                if (!consoleTrust.isEmpty()) {
                    emit diagnostic(
                        "Console TLS: saved certificate fingerprint matched");
                    socket->ignoreSslErrors(errors);
                } else {
                    consoleCandidate = socket->peerCertificate();
                }
            });
        connect(socket, &QSslSocket::encrypted, this, begin);
        socket->connectToHostEncrypted(launch.host, launch.port);
    } else {
        socket->connectToHost(launch.host, launch.port);
    }
}

void Session::send(const QByteArray& bytes)
{
    if (supermicro) {
        if (supermicro->state() != QAbstractSocket::ConnectedState) {
            return;
        }
        if (supermicro->bytesToWrite() > 1024LL * 1024 ||
            supermicro->sendBinaryMessage(bytes) != bytes.size())
        {
            fail("Failed to send Supermicro console message");
        }
        return;
    }
    if (!socket || socket->state() != QAbstractSocket::ConnectedState) {
        return;
    }
    if (socket->bytesToWrite() > 1024LL * 1024) {
        fail("BMC stopped accepting input");
        return;
    }
    if (socket->write(bytes) != bytes.size()) {
        fail("Failed to send console message");
    }
}

void Session::process()
{
    if (socket) {
        buffer += socket->readAll();
    } else if (!supermicro) {
        return;
    }
    if (buffer.size() > MaxPacket + 4096) {
        fail("Console receive limit exceeded");
        return;
    }
    try {
        for (int work = 0; work < 128; ++work) {
            switch (phase) {
                case Phase::Banner:
                    if (buffer.size() < 12) {
                        return;
                    }
                    if (!QRegularExpression("^RFB [0-9]{3}\\.[0-9]{3}\\n$")
                             .match(QString::fromLatin1(buffer.first(12)))
                             .hasMatch())
                    {
                        throw Error("Invalid RFB banner");
                    }
                    send(buffer.first(12));
                    buffer.remove(0, 12);
                    phase = Phase::Security;
                    break;
                case Phase::Security: {
                    if (buffer.isEmpty()) {
                        return;
                    }
                    const int count = quint8(buffer[0]);
                    if (!count) {
                        throw Error("BMC refused security negotiation");
                    }
                    if (buffer.size() < count + 1) {
                        return;
                    }
                    const auto types = buffer.mid(1, count);
                    if (openBmc) {
                        // Only the authenticated X14 viewer uses RFB None over
                        // WSS.
                        if (types != QByteArray(1, 1)) {
                            throw Error(
                                "Unexpected OpenBMC RFB security types");
                        }
                        send(types);
                        buffer.remove(0, count + 1);
                        phase = Phase::Auth;
                        break;
                    }
                    if (!types.contains(char(16))) {
                        throw Error(
                            "Only ATEN token authentication (type 16) is "
                            "supported");
                    }
                    send(QByteArray(1, char(16)));
                    buffer.remove(0, count + 1);
                    phase = Phase::Challenge;
                    break;
                }
                case Phase::Challenge:
                    if (buffer.size() < 24) {
                        return;
                    }
                    buffer.remove(0, 24);
                    if (supermicro) {
                        // HTML5 uses a 24-byte ticket, 24 reserved bytes and
                        // client type zero.
                        send(launch.user.toLatin1() + QByteArray(25, 0));
                    } else {
                        send(credentials(launch.user, launch.password));
                    }
                    launch.user.clear();
                    launch.password.clear();
                    phase = Phase::Auth;
                    break;
                case Phase::Auth:
                    if (buffer.size() < 4) {
                        return;
                    }
                    if (be32(buffer, 0) != 0) {
                        throw Error(
                            "BMC rejected console credentials; obtain a fresh "
                            "token");
                    }
                    buffer.remove(0, 4);
                    send(QByteArray(1, openBmc ? 1 : 0));
                    phase = Phase::Init;
                    break;
                case Phase::Init: {
                    if (buffer.size() < 24) {
                        return;
                    }
                    // ServerInit: BE16 dimensions, pixel format, BE32 name
                    // length, name bytes and the existing 12-byte ATEN
                    // extension.
                    const auto nameLength = be32(buffer, 20);
                    if (nameLength > 65536) {
                        throw Error("Server name is too long");
                    }
                    const auto initSize = (openBmc ? 24 : 36) + nameLength;
                    if (buffer.size() < initSize) {
                        return;
                    }
                    const QSize size(be16(buffer, 0), be16(buffer, 2));
                    decoder->resize(size);
                    buffer.remove(0, initSize);
                    phase = Phase::Messages;
                    established = true;
                    deadline.stop();
                    received.start();
                    fullFrame.start();
                    heartbeat.start();
                    uptime.start();
                    powerPoll.start();
                    videoBytes = frames = 0;
                    powerState = -1;
                    if (openBmc) {
                        // RGBX, raw rectangles and DesktopSize. OpenBMC also
                        // sends Tight JPEG for the live ASPEED video.
                        send(
                            QByteArray::fromHex(
                                "000000002018000100ff00ff00ff000810000000"));
                        send(QByteArray::fromHex("0200000200000000ffffff21"));
                        openBmcPower();
                    } else {
                        send(consoleStartup());
                    }
                    // The initial full request below also covers a format
                    // change.
                    if (imageMode && !openBmc) {
                        send(displaySettings(quality, imageMode));
                    }
                    forceFull = true;
                    requestFrame();
                    // Desktop state listeners can synchronously request video.
                    // Publish the connection only after startup is on the wire.
                    setStatus("Connected — click the console to send input");
                    break;
                }
                case Phase::Messages:
                    if (!(openBmc ? consumeOpenBmc() : consumeMessage())) {
                        return;
                    }
                    received.restart();
                    retryCount = 0;
                    break;
                default:
                    return;
            }
        }
        QTimer::singleShot(0, this, &Session::process);
    } catch (const std::exception& e) {
        fail(QString::fromUtf8(e.what()));
    }
}

bool Session::consumeMessage()
{
    if (buffer.isEmpty()) {
        return false;
    }
    const auto type = ServerMessageType(quint8(buffer[0]));
    qsizetype length = 0;
    if (type == ServerMessageType::FramebufferUpdate) {
        if (buffer.size() < 4) {
            return false;
        }
        const int count = be16(buffer, 2);
        if (count > 4096) {
            throw Error("Too many framebuffer rectangles");
        }
        length = 4;
        for (int i = 0; i < count; ++i) {
            if (buffer.size() < length + 20) {
                return false;
            }
            const auto rectangle = FramebufferRectangle::parse(buffer, length);
            const auto payloadLength = rectangle.payloadLength;
            if (payloadLength > MaxPacket ||
                length + FramebufferRectangle::WireSize + payloadLength >
                    MaxPacket)
            {
                throw Error("Framebuffer update is too large");
            }
            length += FramebufferRectangle::WireSize + payloadLength;
            if (buffer.size() < length) {
                return false;
            }
        }
        qsizetype pos = 4;
        bool changed = false, noSignal = false;
        for (int i = 0; i < count; ++i) {
            const auto rectangle = FramebufferRectangle::parse(buffer, pos);
            const int x = rectangle.x, y = rectangle.y;
            const int width = rectangle.width, height = rectangle.height;
            const auto encoding = rectangle.encoding;
            const auto payloadLength = rectangle.payloadLength;
            emit diagnostic(
                QString("Video rectangle %1x%2 at %3,%4, encoding %5, %6 bytes")
                    .arg(width)
                    .arg(height)
                    .arg(x)
                    .arg(y)
                    .arg(encoding)
                    .arg(payloadLength));
            if (!payloadLength) {
                noSignal |= width >= 0x8000 || height >= 0x8000;
            } else {
                if (x == 0 && y == 0 &&
                    decoder->image().size() != QSize(width, height))
                {
                    decoder->resize({width, height});
                    forceFull = true;
                }
                try {
                    const auto packet = buffer.mid(
                        pos + FramebufferRectangle::WireSize,
                        payloadLength);
                    emit videoPacket(packet, encoding);
                    if (!decoder) {
                        return false;
                    }
                    const bool decoded = decoder->decode(packet, encoding);
                    changed |= decoded;
                    if (videoTrace.active() && !videoTrace.recordVideo(
                                                   packet,
                                                   encoding,
                                                   decoder->image(),
                                                   decoded,
                                                   x,
                                                   y))
                    {
                        emit diagnostic(
                            "Video trace stopped: size limit or write error");
                    }
                } catch (...) {
                    emit unsupportedFrame(buffer.mid(
                        pos + FramebufferRectangle::WireSize,
                        payloadLength));
                    throw;
                }
            }
            pos += FramebufferRectangle::WireSize + payloadLength;
        }
        buffer.remove(0, length);
        pending = false;
        videoBytes += quint64(length);
        ++updates;
        if (noSignal) {
            emit clearFrame();
            setStatus("Connected — no video signal");
        } else if (changed) {
            ++frames;
            emit frameReady(decoder->image());
            setStatus(
                controlling ? "Connected — controlling"
                            : "Connected — view only");
        }
        nextFrame.start(frameInterval);
        return true;
    }
    switch (type) {
        case ServerMessageType::Cursor:
            if (buffer.size() < 21) {
                return false;
            }
            length = 21;
            if (be32(buffer, 17) == 1) {
                const quint64 pixels =
                    quint64(be32(buffer, 9)) * be32(buffer, 13);
                if (pixels > 1024LL * 1024) {
                    throw Error("Cursor bitmap is too large");
                }
                length = 25 + qsizetype(pixels) * 2;
            }
            break;
        case ServerMessageType::Keepalive:
            length = 2;
            break;
        case ServerMessageType::Reserved35:
            length = 6;
            break;
        case ServerMessageType::PowerState:
            length = 4;
            break;
        case ServerMessageType::UserNotice:
            length = 265;
            break;
        case ServerMessageType::Reserved3c:
            length = 9;
            break;
        default:
            throw Error(
                "Unknown server message; connection closed to preserve stream "
                "alignment");
    }
    if (buffer.size() < length) {
        return false;
    }
    if (type == ServerMessageType::PowerState) {
        powerState = buffer[3] ? 1 : 0;
        emit stateChanged();
    }
    if (type == ServerMessageType::UserNotice) {
        const auto index = be32(buffer, 1), kind = be32(buffer, 5);
        const auto info =
            QString::fromLatin1(buffer.mid(9, 256).split('\0').first())
                .trimmed();
        const auto sid = info.section(' ', 0, 0);
        if (kind == 1) {
            if (index > 1) {
                userBurst.append(info);
            } else if (!userBurst.isEmpty()) {
                userBurst.append(info);
                sessionUsers = userBurst;
                userBurst.clear();
            } else {
                for (int i = sessionUsers.size() - 1; i >= 0; --i) {
                    if (sessionUsers[i].section(' ', 0, 0) == sid) {
                        sessionUsers.removeAt(i);
                    }
                }
                sessionUsers.append(info);
            }
        } else if (kind == 2) {
            for (int i = sessionUsers.size() - 1; i >= 0; --i) {
                if (sessionUsers[i].section(' ', 0, 0) == sid) {
                    sessionUsers.removeAt(i);
                }
            }
        } else if (kind != 7) {
            emit diagnostic(QString("BMC notice %1: %2").arg(kind).arg(info));
        }
        const bool grant = !(be32(buffer, 1) == 1 && be32(buffer, 5) == 4);
        if (!grant) {
            releaseInput();
        }
        controlling = grant;
        setStatus(grant ? "Connected — controlling" : "Connected — view only");
    }
    buffer.remove(0, length);
    return true;
}

void Session::requestFrame()
{
    if (!connected() || megaRac || !streaming) {
        return;
    }
    const bool overdue = pending && frameRequested.isValid() &&
                         frameRequested.elapsed() >= 10000;
    const bool periodic =
        fullSeconds > 0 && fullFrame.elapsed() >= fullSeconds * 1000LL;
    const bool full = forceFull || duplicateEndpoint || fullSeconds < 0 ||
                      periodic || overdue;
    // Continuous-full mode still waits for replies; explicit/periodic refresh
    // and the watchdog may supersede an outstanding incremental request.
    if (pending && !forceFull && !periodic && !overdue) {
        return;
    }
    forceFull = false;
    pending = true;
    ++requests;
    if (full) {
        ++fullRequests;
    }
    if (videoTrace.active()) {
        videoTrace.record(
            {{"type", "request"},
             {"sequence", double(requests)},
             {"full", full}});
    }
    frameRequested.restart();
    // X14 sends a raw framebuffer alongside live JPEG for full requests.
    // Use normal incremental RFB updates between explicit refreshes.
    send(updateRequest(decoder->image().size(), !full));
    if (full) {
        fullFrame.restart();
    }
}

void Session::refresh()
{
    if (megaRac) {
        megaRac->refresh();
        return;
    }
    forceFull = true;
    requestFrame();
}

void Session::key(quint32 usage, bool down)
{
    if (!connected() || !controlling || !usage) {
        ++rejectedInput;
        return;
    }
    ++keyEvents;
    if (megaRac) {
        megaRac->key(usage, down);
        return;
    }
    if (down) {
        held.insert(usage);
    } else {
        held.remove(usage);
    }
    sendKey(usage, down);
}

void Session::pointer(int x, int y, int mask)
{
    if (!connected() || !controlling) {
        ++rejectedInput;
        return;
    }
    ++pointerEvents;
    if (megaRac) {
        megaRac->pointer(x, y, unsigned(mask));
        return;
    }
    lastPointer = {
        qBound(0, x, decoder->image().width() - 1),
        qBound(0, y, decoder->image().height() - 1)};
    buttons = mask;
    sendPointer(mask);
}

void Session::releaseInput()
{
    if (megaRac) {
        megaRac->releaseInput();
        return;
    }
    const auto keys = held;
    held.clear();
    const bool releaseButtons = buttons != 0;
    buttons = 0;
    for (auto usage: keys) {
        sendKey(usage, false);
    }
    if (releaseButtons) {
        sendPointer(0);
    }
}

void Session::ctrlAltDelete()
{
    releaseInput();
    key(0xe0, true);
    key(0xe2, true);
    key(0x4c, true);
    key(0x4c, false);
    key(0xe2, false);
    key(0xe0, false);
}
}   // namespace aten

namespace aten {
void Session::power(int command)
{
    if (!powerControls() || command < 0 || command > 3) {
        return;
    }
    if (megaRac) {
        megaRac->power(command);
    } else if (openBmc) {
        openBmcPower(command);
    } else {
        QByteArray request(2, 0);
        request[0] = 0x1a;   // Power command: off/on/reset/ACPI in byte 1.
        request[1] = char(command);
        send(request);
    }
}

void Session::hotplug()
{
    if (atenControls()) {
        send(QByteArray(1, 0x3a));
    }
}

void Session::combo(const QList<quint32>& keys)
{
    releaseInput();
    for (auto usage: keys) {
        key(usage, true);
    }
    for (auto usage = keys.crbegin(); usage != keys.crend(); ++usage) {
        key(*usage, false);
    }
}

void Session::setDisplay(int requestedQuality, int mode)
{
    quality = qBound(0, requestedQuality, 11);
    imageMode = mode == 422 || mode == 444 ? mode : 0;
    // Mode 0 leaves the current BMC settings untouched.
    if (imageMode && atenControls()) {
        send(displaySettings(quality, imageMode));
        refresh();
    }
}

void Session::setStreaming(bool active, int interval, int full)
{
    if (streaming != active || frameInterval != qBound(0, interval, 1000) ||
        fullSeconds != qBound(-1, full, 60))
    {
        emit diagnostic(
            QString(
                "Streaming: active=%1 intervalMs=%2 fullSeconds=%3 pending=%4")
                .arg(active)
                .arg(interval)
                .arg(full)
                .arg(pending));
    }
    const bool resumed = !streaming && active;
    streaming = active;
    frameInterval = qBound(0, interval, 1000);
    fullSeconds = qBound(-1, full, 60);
    if (megaRac) {
        megaRac->setStreaming(active);
        return;
    }
    if (!active) {
        nextFrame.stop();
    } else {
        if (resumed) {
            forceFull = true;
        }
        requestFrame();
    }
}

void Session::setDuplicateEndpoint(bool duplicate)
{
    if (megaRac) {
        return;
    }
    if (duplicateEndpoint == duplicate) {
        return;
    }
    duplicateEndpoint = duplicate;
    emit diagnostic(
        duplicate
            ? "Duplicate endpoint: using full frames for concurrent sessions"
            : "Duplicate endpoint cleared: restoring configured refresh "
              "policy");
    // A second tab can be detected during the connected notification.
    // The initial full frame already covers that resync.
    if (pending && updates == 0) {
        return;
    }
    forceFull = true;
    requestFrame();
}

bool Session::startVideoTrace(const QString& path)
{
    if (!videoTrace.start(path)) {
        return false;
    }
    emit diagnostic("Recording video packets (screen content): " + path);
    refresh();
    return true;
}

void Session::stopVideoTrace()
{
    videoTrace.stop();
    emit diagnostic("Video trace stopped");
}

void Session::waitForShutdown(const QList<Session*>& sessions)
{
    QList<QPointer<Session>> pending;
    for (auto* session: sessions) {
        if (session->keepMedia || session->logoutPending()) {
            pending.append(session);
        }
    }
    if (pending.isEmpty()) {
        return;
    }
    // Media detach and HTTP logout have separate 1 s and 3 s deadlines.
    QEventLoop loop;
    QTimer poll;
    connect(
        &poll,
        &QTimer::timeout,
        &loop,
        [&]
        {
            for (const auto& session: pending) {
                if (session &&
                    (session->keepMedia || session->logoutPending())) {
                    return;
                }
            }
            loop.quit();
        });
    poll.start(25);
    QTimer::singleShot(4500, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
}

QString Session::information() const
{
    if (!connected()) {
        return statusText;
    }
    const double seconds = uptime.isValid() ? uptime.elapsed() / 1000.0 : 0;
    const auto size = megaRac   ? megaRac->size()
                      : decoder ? decoder->image().size()
                                : QSize();
    return QString(
               "Endpoint: %1:%2\nTransport: %3\nDisplay: %4 × %5\nInput: "
               "%6\nFrames: %7\nAverage FPS: %8\nVideo received: %9 "
               "MiB\nUptime: %10 seconds\n%11")
        .arg(megaRac ? baseUrl.host() : mediaLaunch.host)
        .arg(megaRac ? baseUrl.port(443) : mediaLaunch.port)
        .arg(
            openBmc           ? "Supermicro OpenBMC (WSS)"
            : supermicro      ? "Supermicro (WSS)"
            : megaRac         ? "MegaRAC (WSS)"
            : mediaLaunch.tls ? "ATEN (TLS)"
                              : "Plain TCP")
        .arg(qMax(0, size.width()))
        .arg(qMax(0, size.height()))
        .arg(controlling ? "Controlling" : "View only")
        .arg(frames)
        .arg(seconds > 0 ? frames / seconds : 0, 0, 'f', 1)
        .arg(
            (megaRac ? megaRac->videoBytes() : videoBytes) / 1048576.0,
            0,
            'f',
            2)
        .arg(int(seconds))
        .arg(statusText);
}
}   // namespace aten

namespace aten {
void Session::setAutoReconnect(bool enabled, const QVariantMap& options)
{
    if (enabled && options.value("autoArm", true).toBool()) {
        reconnectOptions = options;
    } else {
        reconnectOptions.clear();
        if (phase == Phase::Reconnecting) {
            close();
        }
    }
}
}   // namespace aten

namespace aten {
Session::~Session()
{
    setKeepMedia(false);
    close();
}

void Session::setKeepMedia(bool value)
{
    keepMedia = value;
    if (!value && deferredLogout) {
        auto logout = std::move(deferredLogout);
        deferredLogout = {};
        logout();
    }
}
}   // namespace aten
