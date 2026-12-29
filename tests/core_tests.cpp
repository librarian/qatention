#include "core/debuglog.h"
#include "core/decoder.h"
#include "core/media.h"
#include "core/megarac.h"
#include "core/profiles.h"
#include "core/protocol.h"
#include "core/session.h"

#include <QBuffer>
#include <QFile>
#include <QMessageAuthenticationCode>
#include <QNetworkRequest>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSslConfiguration>
#include <QSslKey>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QWebSocketServer>
#include <QtEndian>
#include <QtTest>

#include <atomic>
#include <thread>
#include <utility>

using namespace aten;

static QByteArray hermon(int w, int h, quint16 pixel)
{
    QByteArray p(10 + w * h * 2, 0);
    p[0] = 1;
    put32(p, 6, quint32(p.size()));
    for (int i = 10; i < p.size(); i += 2) {
        qToLittleEndian(pixel, p.data() + i);
    }
    return p;
}

static QByteArray frameMessage(const QByteArray& p, int w, int h)
{
    QByteArray b(24, 0);
    put16(b, 2, 1);
    put16(b, 8, w);
    put16(b, 10, h);
    put32(b, 20, quint32(p.size()));
    return b + p;
}

// Console endpoint that, like older BMC firmware, accepts one client
// certificate.
class PinnedConsole: public QTcpServer
{
public:
    QSslKey key;
    QSslCertificate cert, trusted;
    QList<QSslCertificate> offered;
    int connections = 0;
    bool enforceExpiry = false;

    void incomingConnection(qintptr descriptor) override
    {
        ++connections;
        auto* socket = new QSslSocket(this);
        socket->setSocketDescriptor(descriptor);
        socket->setLocalCertificate(cert);
        socket->setPrivateKey(key);
        socket->setPeerVerifyMode(QSslSocket::VerifyPeer);
        auto tls = socket->sslConfiguration();
        tls.setHandshakeMustInterruptOnError(true);
        socket->setSslConfiguration(tls);
        // An unanswered error aborts the handshake with the matching TLS alert.
        connect(
            socket,
            &QSslSocket::handshakeInterruptedOnError,
            this,
            [this, socket](const QSslError& error)
            {
                if (offered.isEmpty() ||
                    offered.last() != error.certificate()) {
                    offered << error.certificate();
                }
                if (error.certificate() == trusted &&
                    (!enforceExpiry ||
                     error.error() != QSslError::CertificateExpired))
                {
                    socket->continueInterruptedHandshake();
                }
            });
        connect(
            socket,
            &QSslSocket::sslErrors,
            socket,
            [socket] { socket->ignoreSslErrors(); });
        connect(
            socket,
            &QSslSocket::encrypted,
            socket,
            [socket] { socket->write("RFB 003.008\n"); });
        socket->startServerEncryption();
    }
};

class WebBmc: public QTcpServer
{
public:
    int logins = 0, logouts = 0, mediaRequests = 0;
    QList<QByteArray> loggedOutCookies;
    QWebSocketServer* console = nullptr;
    bool reject = false;
    int loginError = 0;
    bool cgiViewer = false;
    bool sharedMounted = false, invalidShareStatus = false;
    QList<QByteArray> shareRequests;
    bool openBmc = false;
    QByteArray vendor = "Supermicro";
    QByteArray viewer = "/redfish/fixture.IKVM";
    QByteArray ticket = "abcdefghijklmnopqrstuv==";
    int redfishLogins = 0;
    bool validToken = false;
    quint16 consolePort = 0;
    QSslKey key;
    QSslCertificate cert;
    QList<QSslCertificate> chain;

    bool listenOpenBmc(QWebSocketServer& server)
    {
        QFile pfx(":/resources/client.pfx");
        console = &server;
        openBmc = true;
        viewer = "/ikvm?sess=viewer1234";
        return pfx.open(QIODevice::ReadOnly) &&
               QSslCertificate::importPkcs12(&pfx, &key, &cert) &&
               listen(QHostAddress::LocalHost);
    }

    void incomingConnection(qintptr descriptor) override
    {
        auto* socket = new QSslSocket(this);
        socket->setSocketDescriptor(descriptor);
        socket->setLocalCertificate(cert);
        if (!chain.isEmpty()) {
            socket->setLocalCertificateChain(chain);
        }
        socket->setPrivateKey(key);
        socket->setPeerVerifyMode(QSslSocket::VerifyNone);
        auto data = std::make_shared<QByteArray>();
        connect(
            socket,
            &QSslSocket::readyRead,
            this,
            [this, socket, data]
            {
                if (console && data->isEmpty()) {
                    if (socket->bytesAvailable() < 8) {
                        return;
                    }
                    if (socket->peek(8) == "GET /kvm" ||
                        socket->peek(8) == "GET /vm " ||
                        socket->peek(8) == "GET /pag" ||
                        socket->peek(8) == "GET / HT")
                    {
                        socket->disconnect(this);
                        console->handleConnection(socket);
                        return;
                    }
                }
                *data += socket->readAll();
                if (*data == mediaControl(8)) {
                    ++mediaRequests;
                    data->clear();
                    return;
                }
                if (!data->contains("\r\n\r\n")) {
                    return;
                }
                if (data->startsWith("POST /cgi/op.cgi ") &&
                    !data->endsWith("op=mount_iso") &&
                    !data->endsWith("op=umount_iso") &&
                    !data->endsWith("op=vm_status"))
                {
                    return;
                }
                if (data->startsWith("POST") &&
                    !data->startsWith("POST /cgi/op.cgi ") &&
                    !data->contains("pwd=password") &&
                    !data->contains("password=password") &&
                    !data->contains("\"Password\":\"password\""))
                {
                    return;
                }
                QByteArray body, headers;
                if (data->startsWith("GET /cgi/logout.cgi")) {
                    ++logouts;
                    for (const auto& line: data->split('\n')) {
                        if (line.toLower().startsWith("cookie:")) {
                            loggedOutCookies.append(line.mid(7).trimmed());
                        }
                    }
                }
                if (openBmc && data->startsWith("POST /cgi/login.cgi")) {
                    body =
                        R"({"error":{"MessageId":"Base.1.10.ResourceAtUriUnauthorized"}})";
                    socket->write(
                        "HTTP/1.1 401 Unauthorized\r\nConnection: "
                        "close\r\nContent-Length: " +
                        QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    socket->disconnectFromHost();
                    return;
                }
                if (!cgiViewer && (console || loginError) &&
                    data->startsWith("POST /cgi/login.cgi"))
                {
                    socket->write(
                        "HTTP/1.1 " +
                        QByteArray::number(loginError ? loginError : 404) +
                        " Error\r\nContent-Length: "
                        "0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                    return;
                }
                if (data->startsWith("GET /redfish/v1/ ")) {
                    body =
                        R"({"Vendor":")" + vendor +
                        R"(","Links":{"Sessions":{"@odata.id":"/redfish/v1/SessionService/Sessions"}}})";
                } else if (
                    data->startsWith(
                        "POST /redfish/v1/SessionService/Sessions "))
                {
                    ++redfishLogins;
                    headers =
                        "X-Auth-Token: redfish-test-token\r\nSet-Cookie: "
                        "SID=test; Path=/; Secure\r\n";
                    body = openBmc ? R"({"Id":"a1B2c3D4e5"})" : R"({"Id":"5"})";
                } else if (
                    data->startsWith(
                        "GET /redfish/v1/Managers/1/Oem/Supermicro/IKVM "))
                {
                    validToken = data->toLower().contains(
                        "x-auth-token: redfish-test-token");
                    body = R"({"Current interface":"HTML 5","URI":")" + viewer +
                           R"("})";
                } else if (data->startsWith("GET /redfish/v1/Systems/1 ")) {
                    body = R"({"PowerState":"Off"})";
                } else if (data->startsWith("GET /ikvm?sess=viewer1234 ")) {
                    headers =
                        "Set-Cookie: IKVM-SESS=viewerCookie; Path=/; "
                        "Secure\r\nSet-Cookie: SESSION=test; Path=/; "
                        "Secure\r\n";
                    body =
                        R"(<input id="noVNC_setting_path" type="text" value="page/kvm/0">)";
                } else if (
                    data->startsWith("GET /redfish/fixture.IKVM ") ||
                    data->startsWith(
                        "GET "
                        "/cgi/"
                        "url_redirect.cgi?url_name=man_ikvm_html5_bootstrap "))
                {
                    body = R"(<input type="hidden" id="entry_value" value=")" +
                           ticket + R"(">)";
                    body +=
                        R"re(<script>SmcCsrfInsert ("CSRF_TOKEN", "viewerCsrf");</script>)re";
                } else if (
                    data->startsWith("POST /cgi/op.cgi ") &&
                    data->toLower().contains("csrf_token: viewercsrf") &&
                    data->toLower().contains("cookie: sid=1"))
                {
                    const auto op = data->mid(data->indexOf("\r\n\r\n") + 4);
                    shareRequests.append(op);
                    if (op == "op=vm_status") {
                        body =
                            invalidShareStatus
                                ? R"(<VM><CODE NO="1" STATUS="1"/>)"
                                : QByteArray("<VM><CODE NO=\"1\" STATUS=\"") +
                                      (sharedMounted ? "1" : "0") + "\"/></VM>";
                    } else if (op == "op=mount_iso" || op == "op=umount_iso") {
                        sharedMounted = op == "op=mount_iso";
                        body = "VMCOMCODE=001";
                    }
                } else if (
                    data->startsWith(
                        openBmc
                            ? "DELETE "
                              "/redfish/v1/SessionService/Sessions/a1B2c3D4e5 "
                            : "DELETE "
                              "/redfish/v1/SessionService/Sessions/5 ") &&
                    data->toLower().contains(
                        "x-auth-token: redfish-test-token"))
                {
                    ++logouts;
                    body = R"({"Message":"Session deleted"})";
                } else if (data->startsWith("POST /api/session")) {
                    headers = "Set-Cookie: QSESSIONID=test; Path=/; Secure\r\n";
                    body = R"({"CSRFToken":"fixture"})";
                } else if (
                    data->startsWith("GET /api/settings/media/h5viewercfg"))
                {
                    body = R"({"token":"fixture","session":"fixture"})";
                } else if (data->startsWith("DELETE /api/session")) {
                    ++logouts;
                } else if (data->startsWith("POST /cgi/login.cgi")) {
                    ++logins;
                    if (!reject) {
                        headers =
                            "Set-Cookie: SID=" + QByteArray::number(logins) +
                            "; Path=/\r\n";
                    }
                } else if (data->startsWith("GET /cgi/url_redirect")) {
                    body =
                        "<jnlp><application-desc><argument>127.0.0.1</"
                        "argument><argument>token" +
                        QByteArray::number(logins) +
                        "</argument><argument>pass</argument><argument>host</"
                        "argument><argument>" +
                        QByteArray::number(consolePort) +
                        "</argument><argument>623</argument><argument>1</"
                        "argument><argument>1</argument><argument>0</"
                        "argument><argument>5900</argument></"
                        "application-desc></jnlp>";
                    if (cgiViewer) {
                        body.replace(
                            "<argument>0</argument><argument>5900</argument>",
                            "<argument>1</argument><argument>" +
                                QByteArray::number(consolePort) +
                                "</argument>");
                    }
                }
                socket->write(
                    "HTTP/1.1 200 OK\r\n" + headers +
                    "Content-Length: " + QByteArray::number(body.size()) +
                    "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        connect(
            socket,
            &QSslSocket::disconnected,
            socket,
            &QObject::deleteLater);
        socket->startServerEncryption();
    }
};

class CoreTests: public QObject
{
    Q_OBJECT
private slots:

    void parallelDecoderContexts()
    {
        // Exercise the Qt adapter with independent native decoder instances.
        // There is no process-wide lock or state swap between sessions.
        std::atomic<bool> failed = false;
        auto decode = [&failed](bool white)
        {
            Decoder decoder;
            decoder.resize({8, 8});
            const auto packet = QByteArray::fromHex(
                white ? "000001bc0000205300000000"
                      : "000001bc0000205100000000");
            for (int iteration = 0; iteration < 200; ++iteration) {
                decoder.decode(packet, 0x57);
                const auto expected =
                    white ? qRgb(255, 255, 255) : qRgb(0, 0, 0);
                if (decoder.image().pixel(0, 0) != expected) {
                    failed = true;
                }
            }
        };
        std::thread first(decode, true), second(decode, false);
        first.join();
        second.join();
        QVERIFY(!failed);
    }

    void boundedMediaParsing()
    {
        QVERIFY_EXCEPTION_THROWN(
            MediaFrameHeader::parse(QByteArray(7, 0)),
            Error);
        QByteArray header(8, 0);
        header[0] = 0x11;
        putLittle32(header, 4, 30);
        QVERIFY_EXCEPTION_THROWN(MediaFrameHeader::parse(header), Error);
        putLittle32(header, 4, 31);
        QCOMPARE(MediaFrameHeader::parse(header).payloadLength, quint32(31));
        QByteArray command(31, 0);
        command.replace(0, 4, "USBC");
        command[14] = 10;
        command[12] = char(0x80);
        putLittle32(command, 4, 0x12345678);
        putLittle32(command, 8, 2048);
        const auto parsed = UsbCommandBlock::parse(command);
        QCOMPARE(
            parsed.status(1024, 0).toHex(),
            QByteArray("55534253785634120004000000"));
        QVERIFY_EXCEPTION_THROWN(parsed.status(2049, 0), Error);
        command[14] = 17;
        QVERIFY_EXCEPTION_THROWN(UsbCommandBlock::parse(command), Error);
        QVERIFY_EXCEPTION_THROWN(little32(QByteArray(3, 0), 0), Error);
    }

    void consoleCertificatePinning()
    {
        auto load = [](const char* name)
        {
            QFile f(QString(":/tls/tests/certificates/") + name);
            f.open(QIODevice::ReadOnly);
            return f.readAll();
        };
        WebBmc bmc;
        bmc.cert = QSslCertificate(load("leaf.pem"));
        bmc.key = QSslKey(load("leaf.key"), QSsl::Rsa);
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        QVariantMap options{
            {"host", "localhost"},
            {"port", bmc.serverPort()},
            {"user", "admin"},
            {"password", "password"},
            {"autoArm", false},
            {"tls", true},
            {"allowUntrusted", false}};
        Session session;
        QSignalSpy prompt(&session, &Session::consoleCertificateUntrusted);
        session.open(options);
        QTRY_COMPARE(prompt.size(), 1);
        QVERIFY(!session.busy());
        const QVariantMap pin{
            {"host", "localhost"},
            {"port", bmc.serverPort()},
            {"sha256",
             QString::fromLatin1(
                 bmc.cert.digest(QCryptographicHash::Sha256).toHex())}};
        options["consoleTrust"] = pin;
        session.open(options);
        QTRY_COMPARE(session.status(), QString("Authenticating console…"));
        QCOMPARE(prompt.size(), 1);
        session.close();
        // Pin mismatch must reject even a normally trusted certificate and the
        // broad compatibility setting.
        const auto original = QSslConfiguration::defaultConfiguration();

        struct Restore
        {
            QSslConfiguration config;

            ~Restore()
            {
                QSslConfiguration::setDefaultConfiguration(config);
            }
        } restore{original};

        auto config = original;
        config.setCaCertificates({QSslCertificate(load("root.pem"))});
        QSslConfiguration::setDefaultConfiguration(config);
        bmc.chain = {bmc.cert, QSslCertificate(load("issuer.pem"))};
        auto wrong = pin;
        wrong["sha256"] = QString(64, '0');
        options["consoleTrust"] = wrong;
        options["allowUntrusted"] = true;
        session.open(options);
        QTRY_VERIFY(!session.busy());
        QVERIFY(session.status().contains("changed"));
        QCOMPARE(prompt.size(), 1);
        options["consoleTrust"] = pin;
        options["tls"] = false;
        session.open(options);
        QTRY_VERIFY(!session.busy());
        QVERIFY(session.status().contains("changed"));
        QTemporaryDir dir;
        Profiles profiles(dir.filePath("profiles.json"));
        options["consoleTrust"] = pin;
        QVERIFY(profiles.save("BMC", options));
        Profiles reloaded(dir.filePath("profiles.json"));
        QCOMPARE(
            reloaded.entries().first().toMap().value("consoleTrust").toMap(),
            pin);
    }

    void mediaCertificatePinning()
    {
        Session resources;
        auto load = [](const char* name)
        {
            QFile file(QString(":/tls/tests/certificates/") + name);
            file.open(QIODevice::ReadOnly);
            return file.readAll();
        };
        WebBmc bmc;
        bmc.cert = QSslCertificate(load("leaf.pem"));
        bmc.key = QSslKey(load("leaf.key"), QSsl::Rsa);
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        Launch endpoint;
        endpoint.host = "127.0.0.1";   // Deliberate hostname mismatch.
        endpoint.mediaPort = bmc.serverPort();
        endpoint.tls = true;
        Media media;
        media.probe(endpoint, false);
        QTRY_VERIFY(!media.busy());
        QCOMPARE(bmc.mediaRequests, 0);
        media.probe(endpoint, false, bmc.cert);
        QTRY_COMPARE(bmc.mediaRequests, 1);
        QVERIFY(media.busy());
        media.unmount();
        // An explicit pin wins over the broad compatibility option.
        media.probe(endpoint, true, QSslCertificate(load("root.pem")));
        QTRY_VERIFY(!media.busy());
        QVERIFY(media.status().contains("differs"));
        QCOMPARE(bmc.mediaRequests, 1);
        endpoint.tls = false;
        media.probe(endpoint, true, bmc.cert);
        QTRY_VERIFY(!media.busy());
        QVERIFY(media.status().contains("differs"));
        QCOMPARE(bmc.mediaRequests, 1);
    }

    void httpsMissingIntermediate()
    {
        auto load = [](const char* name)
        {
            QFile f(QString(":/tls/tests/certificates/") + name);
            f.open(QIODevice::ReadOnly);
            return f.readAll();
        };
        const auto original = QSslConfiguration::defaultConfiguration();

        struct Restore
        {
            QSslConfiguration config;

            ~Restore()
            {
                QSslConfiguration::setDefaultConfiguration(config);
            }
        } restore{original};

        auto config = original;
        config.setCaCertificates({QSslCertificate(load("root.pem"))});
        QSslConfiguration::setDefaultConfiguration(config);
        WebBmc bmc;
        bmc.cert = QSslCertificate(load("leaf.pem"));
        bmc.key = QSslKey(load("leaf.key"), QSsl::Rsa);
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        QTcpServer aia;
        QVERIFY(aia.listen(QHostAddress::LocalHost, 18081));
        int downloads = 0;
        const auto der = QSslCertificate(load("issuer.pem")).toDer();
        connect(
            &aia,
            &QTcpServer::newConnection,
            this,
            [&]
            {
                auto* s = aia.nextPendingConnection();
                connect(
                    s,
                    &QTcpSocket::readyRead,
                    s,
                    [&, s]
                    {
                        s->readAll();
                        ++downloads;
                        s->write(
                            "HTTP/1.1 200 OK\r\nContent-Length: " +
                            QByteArray::number(der.size()) +
                            "\r\nConnection: close\r\n\r\n" + der);
                        s->disconnectFromHost();
                    });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            });
        QVariantMap options{
            {"host", "localhost"},
            {"webPort", bmc.serverPort()},
            {"user", "admin"},
            {"password", "password"},
            {"allowUntrusted", false},
            {"autoReconnect", false}};
        Session session;
        session.open(options);
        QTRY_COMPARE(bmc.logins, 1);
        QCOMPARE(downloads, 1);
        QTRY_COMPARE(bmc.logouts, 1);
        session.close();
        // Cached intermediates must never act as trusted roots.
        config.setCaCertificates({});
        QSslConfiguration::setDefaultConfiguration(config);
        Session untrusted;
        untrusted.open(options);
        QTRY_VERIFY(!untrusted.busy());
        QCOMPARE(bmc.logins, 1);
        QVERIFY(untrusted.status().contains("certificate validation failed"));
    }

    void videoTraceReplay()
    {
        QTemporaryDir dir;
        VideoTrace trace;
        const auto path = dir.filePath("video.jsonl");
        QVERIFY(trace.start(path));
        Decoder decoder;
        decoder.resize({8, 8});
        const auto white = QByteArray::fromHex("000001bc0000205300000000");
        QVERIFY(decoder.decode(white, 0x57));
        QVERIFY(trace.record(
            {{"type", "request"}, {"full", true}, {"sequence", 1}}));
        QJsonObject video = {
            {"type", "video"},
            {"width", 8},
            {"height", 8},
            {"encoding", 87},
            {"payload", QString::fromLatin1(white.toBase64())},
            {"imageSha256", QString::fromLatin1(imageHash(decoder.image()))}};
        QVERIFY(trace.record(video));
        // A reconnect resets decoder state; a final disconnect must preserve
        // the last output.
        QVERIFY(trace.record({{"type", "reset"}}));
        QVERIFY(trace.record(video));
        QVERIFY(trace.record({{"type", "reset"}}));
        trace.stop();
        const auto png = dir.filePath("last.png");
        QVERIFY(replayVideoTrace(path, png).contains(
            "packets=2 compared=2 mismatches=0"));
        QCOMPARE(QImage(png).pixel(0, 0), qRgb(255, 255, 255));
        QVERIFY_EXCEPTION_THROWN(replayVideoTrace(path, png), Error);
        QVERIFY(!trace.start(path));   // Never overwrite a recording.
        const auto bad = dir.filePath("bad.jsonl");
        QVERIFY(trace.start(bad));
        video["imageSha256"] = "wrong";
        QVERIFY(trace.record(video));
        trace.stop();
        QVERIFY(replayVideoTrace(bad).contains("mismatches=1"));
        QFile damaged(bad);
        QVERIFY(damaged.open(QIODevice::Append));
        damaged.write("{");
        damaged.close();
        QVERIFY_EXCEPTION_THROWN(replayVideoTrace(bad), Error);
    }

    void bundledClientIdentity()
    {
        Session session;   // Initializes the static certificate resource.
        QSslSocket socket;
        configureClientTls(&socket);
        QVERIFY(!socket.localCertificate().isNull());
        QVERIFY(!socket.privateKey().isNull());
        QCOMPARE(socket.protocol(), QSsl::TlsV1_2);
        // On OpenSSL, compare the portable PEM identity to the original PFX.
        if (QSslSocket::activeBackend() == "openssl") {
            QFile pfx(":/resources/client.pfx");
            QVERIFY(pfx.open(QIODevice::ReadOnly));
            QSslKey key;
            QSslCertificate cert;
            QVERIFY(QSslCertificate::importPkcs12(&pfx, &key, &cert));
            QVERIFY(socket.localCertificate().toDer() == cert.toDer());
            QVERIFY(socket.privateKey().toDer() == key.toDer());
        }
    }

    void legacyClientIdentityIsTriedOnlyWhenRejected()
    {
        if (QSslSocket::activeBackend() != "openssl") {
            QSKIP("The fixture needs OpenSSL to send TLS alerts");
        }
        const auto load = [](const QString& name)
        {
            QFile file(name);
            return file.open(QIODevice::ReadOnly) ? file.readAll()
                                                  : QByteArray();
        };
        Session session;   // Initializes the static certificate resource.
        const QSslCertificate current(load(":/resources/client-cert.pem")),
            old(load(":/resources/client-2016-cert.pem"));
        QVERIFY(!current.isNull() && !old.isNull() && current != old);
        PinnedConsole bmc;
        bmc.cert = QSslCertificate(load(":/tls/tests/certificates/leaf.pem"));
        bmc.key = QSslKey(load(":/tls/tests/certificates/leaf.key"), QSsl::Rsa);
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        const auto open =
            [&](const QSslCertificate& trusted, QString mode = "auto")
        {
            bmc.connections = 0;
            bmc.offered.clear();
            bmc.trusted = trusted;
            session.open(
                {{"host", "127.0.0.1"},
                 {"user", "fixture"},
                 {"password", "fixture"},
                 {"autoArm", false},
                 {"clientMode", mode},
                 {"clientFile", ":/resources/client.pfx"},
                 {"port", bmc.serverPort()}});
        };
        const QList<QSslCertificate> onlyCurrent{current}, both{current, old};

        open(current);
        QTRY_COMPARE(session.status(), QString("Authenticating console…"));
        QCOMPARE(bmc.offered, onlyCurrent);
        QVERIFY(!session.mediaEndpoint().identity.legacy);

        open(old);
        QTRY_COMPARE(session.status(), QString("Authenticating console…"));
        QCOMPARE(bmc.offered, both);
        QVERIFY(session.mediaEndpoint().identity.legacy);

        // Virtual media reuses the identity the console settled on.
        auto endpoint = session.mediaEndpoint();
        endpoint.mediaPort = bmc.serverPort();
        bmc.offered.clear();
        Media media;
        media.probe(endpoint, true);
        QTRY_COMPARE(bmc.offered, QList<QSslCertificate>{old});

        // Neither identity is trusted: stop after one retry.
        open(bmc.cert);
        QTRY_VERIFY(!session.busy());
        QCOMPARE(bmc.offered, both);
        QVERIFY(session.status().startsWith("Console connection failed: "));
        QCOMPARE(bmc.connections, 2);

        for (const auto& mode: {"current", "custom"}) {
            open(old, mode);
            QTRY_VERIFY(!session.busy());
            QCOMPARE(bmc.offered, onlyCurrent);
            QCOMPARE(bmc.connections, 1);
        }
        open(old, "legacy");
        QTRY_COMPARE(session.status(), QString("Authenticating console…"));
        QCOMPARE(bmc.offered, QList<QSslCertificate>{old});
        QCOMPARE(bmc.connections, 1);

        bmc.enforceExpiry = true;
        open(old);
        QTRY_VERIFY(!session.busy());
        QCOMPARE(bmc.offered, both);
        QCOMPARE(bmc.connections, 2);
        QVERIFY2(
            session.status().contains("expired on 2026-05-17"),
            qPrintable(session.status()));
        session.close();
    }

    void customClientIdentity()
    {
        Session session;
        QTemporaryDir dir;
        const auto current = loadClientIdentity({{"clientMode", "current"}});
        QVariantMap options{
            {"host", "fixture"},
            {"clientMode", "custom"},
            {"clientFile", ":/resources/client-cert.pem"},
            {"clientKeyFile", ":/resources/client-key.pem"}};
        const auto pem = loadClientIdentity(options);
        QCOMPARE(pem.certificate, current.certificate);
        QVERIFY(!pem.allowLegacyRetry);
        options["clientKeyFile"] = dir.filePath("missing");
        QVERIFY_EXCEPTION_THROWN(loadClientIdentity(options), Error);
        if (QSslSocket::activeBackend() != "openssl") {
            return;
        }
        QFile key(dir.filePath("key.pem"));
        QVERIFY(key.open(QIODevice::WriteOnly));
        const auto encrypted = current.key.toPem("fixture-passphrase");
        QVERIFY(encrypted.contains("ENCRYPTED"));
        QCOMPARE(key.write(encrypted), encrypted.size());
        key.close();
        options["clientKeyFile"] = key.fileName();
        QVERIFY_EXCEPTION_THROWN(loadClientIdentity(options, "wrong"), Error);
        const auto unlocked = loadClientIdentity(options, "fixture-passphrase");
        QVERIFY(unlocked.key.toDer() == current.key.toDer());
        options["clientIdentity"] = QVariant::fromValue(unlocked);
        options["passphrase"] = "fixture-passphrase";
        const auto path = dir.filePath("profiles.json");
        Profiles profiles(path);
        QVERIFY(profiles.save("fixture", options));
        Profiles reopened(path);
        const auto saved = reopened.entries().first().toMap();
        for (const auto* field: {"clientMode", "clientFile", "clientKeyFile"}) {
            QCOMPARE(saved.value(field), options.value(field));
        }
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto json = file.readAll();
        QVERIFY(!json.contains("clientIdentity"));
        QVERIFY(!json.contains("fixture-passphrase"));
        QVERIFY(!json.contains("PRIVATE KEY"));
    }

    void opaquePasswordsSurviveProfileChanges()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath("profiles.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(
            R"({"version":1,"profiles":[{"name":"imported","host":"a","protectedPassword":"fixture"}]})");
        file.close();
        Profiles profiles(file.fileName());
        QVERIFY(!profiles.error().isEmpty());
        QVERIFY(profiles.save("other", {{"host", "b"}}));
        QVERIFY(profiles.save("imported", {{"host", "c"}, {"password", ""}}));
        Profiles reopened(file.fileName());
        const auto entry = reopened.entries().first().toMap();
        QCOMPARE(
            entry.value("protectedPassword").toString(),
            QString("fixture"));
        QVERIFY(!entry.contains("password"));
        QVERIFY(reopened.save(
            "imported",
            {{"host", "c"}, {"password", "replacement"}}));
        Profiles replaced(file.fileName());
        QCOMPARE(
            replaced.entries().first().toMap().value("password").toString(),
            QString("replacement"));
    }

    void profileLimitPreservesLastReadableFile()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("profiles.json");
        Profiles profiles(path);
        QVERIFY(profiles.save("keep", {{"host", "server"}}));
        QVERIFY(!profiles.save(
            "large",
            {{"host", "server"}, {"user", QString(1024LL * 1024, 'x')}}));
        QVERIFY(profiles.error().contains("1 MiB"));
        QCOMPARE(profiles.entries().size(), 1);
        Profiles reopened(path);
        QVERIFY(reopened.error().isEmpty());
        QCOMPARE(reopened.entries().size(), 1);
        QCOMPARE(
            reopened.entries().first().toMap().value("name").toString(),
            QString("keep"));
        QVERIFY(profiles.save("small", {{"host", "other"}}));
    }

    void profilesPersistCredentials()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("profiles.json");
        Profiles p(path);
        QVERIFY(p.save(
            "Office",
            {{"host", "bmc"},
             {"user", "admin"},
             {"password", "SECRET"},
             {"unexpected", "SECRET"}}));
        Profiles loaded(path);
        QCOMPARE(loaded.entries().size(), 1);
        QCOMPARE(
            loaded.entries()[0].toMap().value("user").toString(),
            QString("admin"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto stored = f.readAll();
#ifdef Q_OS_WIN
        QVERIFY(!stored.contains("SECRET"));
        QVERIFY(stored.contains("protectedPassword"));
#else
        QVERIFY(stored.contains("SECRET"));
#endif
        QCOMPARE(
            loaded.entries()[0].toMap().value("password").toString(),
            QString("SECRET"));
        f.close();
        QVERIFY(p.save(
            "Office",
            {{"host", "bmc2"},
             {"autoArm", false},
             {"user", "TOKEN"},
             {"password", "SECRET"}}));
        Profiles manual(path);
        QCOMPARE(manual.entries().size(), 1);
        QCOMPARE(
            manual.entries()[0].toMap().value("user").toString(),
            QString("TOKEN"));
        QCOMPARE(
            manual.entries()[0].toMap().value("password").toString(),
            QString("SECRET"));
        QVERIFY(manual.remove("Office"));
        Profiles empty(path);
        QVERIFY(empty.entries().isEmpty());
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("broken");
        f.close();
        Profiles broken(path);
        QVERIFY(!broken.error().isEmpty());
        QVERIFY(!broken.save("New", {{"host", "bmc"}}));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("broken"));
    }

    void debugLogOptInAndRotation()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("debug.log");
        DebugLog log(path);
        log.write("disabled");
        QVERIFY(!QFile::exists(path));
        log.setEnabled(true);
        log.write("connection failed");
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("connection failed"));
        f.close();
        log.setEnabled(false);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(f.resize(DebugLog::MaxFileBytes));
        f.close();
        log.setEnabled(true);
        QVERIFY(QFile::exists(dir.filePath("debug.1.log")));
        QVERIFY(QFileInfo(path).size() < 1024);
        const auto dump = path + "-unsupported-frame.bin";
        log.capture("first");
        QVERIFY(QFile::exists(dump));
        log.clear();
        QVERIFY(log.text().isEmpty());
        QVERIFY(!QFile::exists(path));
        QVERIFY(!QFile::exists(dir.filePath("debug.1.log")));
        QVERIFY(!QFile::exists(dump));
        log.capture("second");
        QFile packet(dump);
        QVERIFY(packet.open(QIODevice::ReadOnly));
        QCOMPARE(packet.readAll(), QByteArray("second"));
    }

    void debugLogFailureAndHistory()
    {
        QTemporaryDir directory;
        DebugLog log(
            directory.path());   // A directory cannot be opened as a log file.
        log.setEnabled(true);
        QVERIFY(log.text().contains("Cannot write log file"));
        log.write(QString(70000, 'x'));
        QVERIFY(log.text().size() <= 65536);
        QVERIFY(log.text().contains("Cannot write log file"));
        log.setEnabled(false);
        const auto history = log.text();
        log.write("disabled");
        QCOMPARE(log.text(), history);
    }

    void wireVectors()
    {
        QCOMPARE(
            keyEvent(0x41beef, true).toHex(),
            QByteArray("04000100000041beef000000000000000000"));
        QCOMPARE(
            pointerEvent(0x1234, 0x5678, 2).toHex(),
            QByteArray("050002123456780000000000000000000000"));
        QCOMPARE(
            updateRequest({640, 480}, true).toHex(),
            QByteArray("030100000000028001e0"));
        auto c = credentials("user", "pass");
        QCOMPARE(c.size(), 48);
        QCOMPARE(c.first(4), QByteArray("user"));
        QCOMPARE(c.mid(24, 4), QByteArray("pass"));
        QVERIFY_EXCEPTION_THROWN(credentials(QString(25, 'x'), "p"), Error);
        QVERIFY_EXCEPTION_THROWN(be32(QByteArray(3, 0), 0), Error);
    }

    void jnlp()
    {
        const auto xml = QByteArray(
            "<jnlp><application-desc><argument>example.test</"
            "argument><argument>u&amp;x</argument><argument>p</"
            "argument><argument>host</argument><argument>63630</"
            "argument><argument>623</argument><argument>1</"
            "argument><argument>1</argument><argument>1</"
            "argument><argument>5900</argument></application-desc></jnlp>");
        auto l = parseJnlp(xml);
        QCOMPARE(l.port, 5900);
        QVERIFY(l.tls);
        QCOMPARE(l.user, QString("u&x"));
        auto plain = xml;
        plain.replace(
            "<argument>1</argument><argument>5900",
            "<argument>0</argument><argument>5900");
        l = parseJnlp(plain);
        QCOMPARE(l.port, 63630);
        QVERIFY(!l.tls);
        QVERIFY_EXCEPTION_THROWN(parseJnlp("<html>login failed</html>"), Error);
        QVERIFY_EXCEPTION_THROWN(parseJnlp("<!DOCTYPE jnlp><jnlp/>"), Error);
    }

    void x10Launch()
    {
        const auto document = [](const QStringList& arguments)
        {
            return ("<jnlp><application-desc><argument>" +
                    arguments.join("</argument><argument>") +
                    "</argument></application-desc></jnlp>")
                .toUtf8();
        };
        QStringList args = {
            "192.0.2.1",
            "user",
            "pass",
            "null",
            "63630",
            "63631",
            "0",
            "0",
            "1",
            "5900",
            "623",
            "1",
            "cert"};
        const QStringList prefix(10, QString(24, 'x'));
        auto launch = parseJnlp(document(prefix + args));
        QCOMPARE(launch.host, QString("192.0.2.1"));
        QCOMPARE(launch.user, QString("user"));
        QCOMPARE(launch.password, QString("pass"));
        QVERIFY(launch.tls);
        QCOMPARE(launch.port, 5900);
        QCOMPARE(launch.mediaPort, 623);

        args[3] = "1234";
        args[8] = "0";
        launch = parseJnlp(document(prefix + args));
        QVERIFY(!launch.tls);
        QCOMPARE(launch.port, 63630);
        QCOMPARE(launch.mediaPort, 63631);

        args[8] = "2";
        QVERIFY_EXCEPTION_THROWN(parseJnlp(document(prefix + args)), Error);
        args[8] = "1";
        args[9] = "65536";
        QVERIFY_EXCEPTION_THROWN(parseJnlp(document(prefix + args)), Error);

        // A numeric suffix can resemble another launch at offset two.
        args[9] = "5900";
        args[6] = args[7] = "1";
        args[10] = "0";
        launch = parseJnlp(document(args));
        QCOMPARE(launch.host, QString("192.0.2.1"));
        QVERIFY(launch.tls);
        QCOMPARE(launch.port, 5900);
    }

    void hermonFramesAndClipping()
    {
        Decoder d;
        d.resize({17, 17});
        QVERIFY(d.decode(hermon(17, 17, 0x7c00), 0));
        QCOMPARE(d.image().pixel(0, 0), qRgb(248, 0, 0));
        QByteArray tile(528, 0);
        put32(tile, 2, 1);
        tile[14] = 1;
        tile[15] = 1;
        for (int p = 16; p < 528; p += 2) {
            qToLittleEndian<quint16>(0x03e0, tile.data() + p);
        }
        QVERIFY(d.decode(tile, 0));
        QCOMPARE(d.image().pixel(16, 16), qRgb(0, 248, 0));
        QCOMPARE(d.image().pixel(15, 16), qRgb(248, 0, 0));
        tile.chop(1);
        QVERIFY_EXCEPTION_THROWN(d.decode(tile, 0), Error);
        QVERIFY_EXCEPTION_THROWN(d.resize({65535, 65535}), Error);
    }

    void aspeedVqAndSessionIsolation()
    {
        Decoder first, second;
        first.resize({8, 8});
        second.resize({8, 8});
        // 1-colour VQ using cache entry 1 (white), followed by frame-end. Bits
        // are LE words.
        QByteArray white = QByteArray::fromHex("000001bc0000205300000000");
        QVERIFY(first.decode(white, 0x57));
        QCOMPARE(first.image().pixel(0, 0), qRgb(255, 255, 255));
        // Cache entry 0 is black. Ensure another context cannot overwrite the
        // first image.
        QByteArray black = QByteArray::fromHex("000001bc0000205100000000");
        QVERIFY(second.decode(black, 0x57));
        QCOMPARE(second.image().pixel(0, 0), qRgb(0, 0, 0));
        QCOMPARE(first.image().pixel(0, 0), qRgb(255, 255, 255));
        auto snapshot = first.image();
        QVERIFY(first.decode(black, 0x57));
        QCOMPARE(snapshot.pixel(0, 0), qRgb(255, 255, 255));
        auto end = QByteArray::fromHex("000001bc0000009000000000");
        QVERIFY(!first.decode(end, 0x57));
        auto bad = white;
        bad[0] = 12;
        QVERIFY_EXCEPTION_THROWN(first.decode(bad, 0x57), Error);
    }

    void megaRacSessionDetails()
    {
        const auto load = [](const QString& name)
        {
            QFile f(":/tls/tests/certificates/" + name);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const auto original = QSslConfiguration::defaultConfiguration();
        const auto restore = qScopeGuard(
            [&] { QSslConfiguration::setDefaultConfiguration(original); });
        auto config = original;
        config.setCaCertificates({QSslCertificate(load("root.pem"))});
        QSslConfiguration::setDefaultConfiguration(config);
        QWebSocketServer console("fixture", QWebSocketServer::NonSecureMode);
        console.setSupportedSubprotocols({"binary"});
        WebBmc bmc;
        bmc.console = &console;
        bmc.cert = QSslCertificate(load("leaf.pem"));
        bmc.chain = {bmc.cert, QSslCertificate(load("issuer.pem"))};
        bmc.key = QSslKey(load("leaf.key"), QSsl::Rsa);
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        Session session;
        QVERIFY(session.displayPreferencesAvailable());
        session.open(
            {{"host", "localhost"},
             {"webPort", bmc.serverPort()},
             {"user", "admin"},
             {"password", "password"},
             {"autoReconnect", false}});
        QTRY_VERIFY(console.hasPendingConnections() || !session.busy());
        QVERIFY2(console.hasPendingConnections(), qPrintable(session.status()));
        std::unique_ptr<QWebSocket> peer(console.nextPendingConnection());
        QSignalSpy packets(peer.get(), &QWebSocket::binaryMessageReceived);
        peer->sendBinaryMessage(QByteArray::fromHex("1700000000000200"));
        QTRY_COMPARE(packets.size(), 1);
        peer->sendBinaryMessage(QByteArray::fromHex("13000200000000000101"));
        QTRY_VERIFY(session.connected());
        QVERIFY(!session.displayPreferencesAvailable());
        QVERIFY(session.information().contains(
            QString("localhost:%1").arg(bmc.serverPort())));
        QVERIFY(session.information().contains("MegaRAC (WSS)"));
        QTemporaryDir dir;
        const auto trace = dir.filePath("mega.jsonl");
        QVERIFY(session.startVideoTrace(trace));
        QSignalSpy frames(&session, &Session::frameReady);
        // The ASPEED stream spans two WebSocket messages.
        QByteArray header(88, 0);
        qToLittleEndian(quint16(8), header.data() + 6);
        qToLittleEndian(quint16(8), header.data() + 8);
        qToLittleEndian(quint32(8), header.data() + 71);
        peer->sendBinaryMessage(
            QByteArray::fromHex("19005c0000000000") + header +
            QByteArray::fromHex("00002053"));
        peer->sendBinaryMessage(
            QByteArray::fromHex("1900060000000000") + QByteArray(6, 0));
        QTRY_COMPARE(frames.size(), 1);
        session.stopVideoTrace();
        const auto png = dir.filePath("replay.png");
        QVERIFY(replayVideoTrace(trace, png)
                    .contains("packets=1 compared=1 mismatches=0"));
        QCOMPARE(QImage(png).pixel(0, 0), qRgb(255, 255, 255));
        session.close();
        Session::waitForShutdown({&session});
        QCOMPARE(bmc.logouts, 1);
        QVERIFY(session.displayPreferencesAvailable());
        QCOMPARE(session.information(), session.status());
    }

    void megaRacBase64()
    {
        QWebSocketServer server("fixture", QWebSocketServer::NonSecureMode);
        server.setSupportedSubprotocols({"base64"});
        QVERIFY(server.listen(QHostAddress::LocalHost));
        MegaRac client("https://localhost", this);
        client.open(
            QNetworkRequest(server.serverUrl()),
            {{"token", "fixture"}, {"session", "fixture"}});
        QTRY_VERIFY(server.hasPendingConnections());
        std::unique_ptr<QWebSocket> peer(server.nextPendingConnection());
        QCOMPARE(peer->subprotocol(), QString("base64"));
        QSignalSpy packets(peer.get(), &QWebSocket::textMessageReceived);
        peer->sendTextMessage(
            QString::fromLatin1(
                QByteArray::fromHex("1700000000000200").toBase64()));
        QTRY_COMPARE(packets.size(), 1);
        QCOMPARE(
            QByteArray::fromBase64(packets.takeFirst().first().toByteArray())
                .size(),
            462);
        peer->sendTextMessage(
            QString::fromLatin1(
                QByteArray::fromHex("13000200000000000101").toBase64()));
        QTRY_COMPARE(packets.size(), 3);
        QCOMPARE(
            QByteArray::fromBase64(packets.at(1).first().toByteArray()),
            QByteArray::fromHex("2200000000000000"));
        client.close();
    }

    void megaRacFragmentedVideoAndInput()
    {
        QWebSocketServer server("fixture", QWebSocketServer::NonSecureMode);
        server.setSupportedSubprotocols({"binary"});
        QVERIFY(server.listen(QHostAddress::LocalHost));
        MegaRac client("https://localhost", this);
        QSignalSpy ready(&client, &MegaRac::ready);
        QSignalSpy frames(&client, &MegaRac::frameReady);
        QSignalSpy powerStates(&client, &MegaRac::powerState);
        QSignalSpy powerResults(&client, &MegaRac::powerResult);
        QSignalSpy failures(&client, &MegaRac::failed);
        client.open(
            QNetworkRequest(server.serverUrl()),
            {{"token", "fixture"}, {"session", "fixture"}});
        QTRY_VERIFY(server.hasPendingConnections());
        std::unique_ptr<QWebSocket> peer(server.nextPendingConnection());
        QSignalSpy packets(peer.get(), &QWebSocket::binaryMessageReceived);

        const auto packet =
            [](quint16 type, quint16 status, const QByteArray& payload)
        {
            QByteArray bytes(8, 0);
            qToLittleEndian(type, bytes.data());
            qToLittleEndian(quint32(payload.size()), bytes.data() + 2);
            qToLittleEndian(status, bytes.data() + 6);
            bytes.append(payload);
            return bytes;
        };
        const auto allowed = packet(23, 2, {});
        peer->sendBinaryMessage(allowed.first(3));
        peer->sendBinaryMessage(allowed.sliced(3));
        QTRY_COMPARE(packets.size(), 1);
        const auto validation = packets.takeFirst().first().toByteArray();
        QCOMPARE(validation.size(), 462);
        QCOMPARE(qFromLittleEndian<quint16>(validation.constData() + 8), 18);

        peer->sendBinaryMessage(packet(19, 0, QByteArray::fromHex("0101")));
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(ready.first().first().toBool(), false);
        QTRY_COMPARE(packets.size(), 3);
        QCOMPARE(packets.at(1).first().toByteArray(), packet(34, 0, {}));
        packets.clear();
        peer->sendBinaryMessage(packet(34, 1, {}));
        QTRY_COMPARE(powerStates.size(), 1);
        QCOMPARE(powerStates.first().first().toInt(), 1);
        client.power(2);
        QCOMPARE(client.videoBytes(), quint64(0));
        client.key(0xe1, true);
        peer->sendBinaryMessage(packet(50, 6, {}));
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(ready.last().first().toBool(), true);
        QCOMPARE(packets.size(), 0);
        for (int command = 0; command < 4; ++command) {
            const quint16 expected[] = {0, 1, 3, 5};
            client.power(command);
            client.power(command);
            QTRY_COMPARE(packets.size(), 1);
            QCOMPARE(
                packets.takeFirst().first().toByteArray(),
                packet(35, expected[command], {}));
            peer->sendBinaryMessage(packet(36, 0, {}));
            QTRY_COMPARE(powerResults.size(), command + 1);
            QVERIFY(powerResults.last().at(1).toBool());
        }
        client.power(1);
        QTRY_COMPARE(packets.size(), 1);
        packets.clear();
        peer->sendBinaryMessage(packet(36, 1, {}));
        QTRY_COMPARE(powerResults.size(), 5);
        QVERIFY(!powerResults.last().at(1).toBool());

        QByteArray header(88, 0);
        qToLittleEndian(quint16(8), header.data() + 6);
        qToLittleEndian(quint16(8), header.data() + 8);
        qToLittleEndian(quint32(8), header.data() + 71);
        const auto white = QByteArray::fromHex("0000205300000000");
        peer->sendBinaryMessage(packet(25, 0, header + white.first(4)));
        peer->sendBinaryMessage(
            packet(25, 0, QByteArray(2, 0) + white.sliced(4)));
        QTRY_COMPARE(frames.size(), 1);
        auto image = qvariant_cast<QImage>(frames.first().first());
        QCOMPARE(image.size(), QSize(8, 8));
        QCOMPARE(image.pixel(0, 0), qRgb(255, 255, 255));

        QCOMPARE(client.videoBytes(), quint64(98));
        client.key(0xe1, true);
        client.releaseInput();
        QTRY_COMPARE(packets.size(), 2);
        const auto press = packets.first().first().toByteArray();
        const auto release = packets.last().first().toByteArray();
        QCOMPARE(press.sliced(41), QByteArray::fromHex("0200000000000000"));
        QCOMPARE(release.sliced(41), QByteArray(8, 0));
        for (const auto usage: {0x39U, 0x47U, 0x53U}) {
            packets.clear();
            client.key(0xff00U | usage, true);
            client.key(0xff00U | usage, false);
            QTRY_COMPARE(packets.size(), 2);
            QByteArray report(8, 0);
            report[2] = char(usage);
            QCOMPARE(packets.first().first().toByteArray().sliced(41), report);
            QCOMPARE(
                packets.last().first().toByteArray().sliced(41),
                QByteArray(8, 0));
        }
        quint8 checksum = 0;
        for (const auto byte: QByteArrayView(press).sliced(8, 32)) {
            checksum = quint8(checksum + quint8(byte));
        }
        QCOMPARE(checksum, 0);

        packets.clear();
        peer->sendBinaryMessage(packet(10, 0, QByteArray(1, 1)));
        qToLittleEndian(quint16(640), header.data() + 6);
        qToLittleEndian(quint16(480), header.data() + 8);
        peer->sendBinaryMessage(packet(25, 0, header + white));
        QTRY_COMPARE(frames.size(), 2);
        client.pointer(0, 0, 0);
        QTRY_COMPARE(packets.size(), 1);
        QCOMPARE(
            packets.takeFirst().first().toByteArray().sliced(41),
            QByteArray(4, 0));
        for (const int direction: {1, -1}) {
            client.pointer(direction > 0 ? 500 : 0, direction > 0 ? 400 : 0, 9);
            QTRY_COMPARE(packets.size(), 4);
            QPoint total;
            int scroll = 0;
            for (const auto& event: std::as_const(packets)) {
                const auto report = event.first().toByteArray().sliced(41);
                QCOMPARE(report.size(), 4);
                QCOMPARE(report[0], char(1));
                total += QPoint(qint8(report[1]), qint8(report[2]));
                scroll += qint8(report[3]);
            }
            QCOMPARE(total, QPoint(500 * direction, 400 * direction));
            QCOMPARE(scroll, 1);
            packets.clear();
        }
        client.releaseInput();
        QTRY_COMPARE(packets.size(), 1);
        QCOMPARE(
            packets.takeFirst().first().toByteArray().sliced(41),
            QByteArray(4, 0));
        QCOMPARE(failures.size(), 0);
        client.close();
    }

    void megaRacVirtualMediaReadsAndDetaches()
    {
        const auto load = [](const QString& name)
        {
            QFile file(":/tls/tests/certificates/" + name);
            file.open(QIODevice::ReadOnly);
            return file.readAll();
        };
        auto tls = QSslConfiguration::defaultConfiguration();
        tls.setLocalCertificateChain(
            {QSslCertificate(load("leaf.pem")),
             QSslCertificate(load("issuer.pem"))});
        tls.setPrivateKey(QSslKey(load("leaf.key"), QSsl::Rsa));
        tls.setPeerVerifyMode(QSslSocket::VerifyNone);
        QWebSocketServer server("media fixture", QWebSocketServer::SecureMode);
        server.setSslConfiguration(tls);
        server.setSupportedSubprotocols({"binary"});
        QVERIFY(server.listen(QHostAddress::LocalHost));

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile image(directory.filePath("fixture.iso"));
        const QByteArray sector(2048, 'V');
        QVERIFY(image.open(QIODevice::WriteOnly));
        QCOMPARE(image.write(sector), sector.size());
        image.close();
        auto endpoint = server.serverUrl();
        endpoint.setHost("localhost");
        QNetworkRequest request(endpoint);
        auto clientTls = QSslConfiguration::defaultConfiguration();
        clientTls.setCaCertificates({QSslCertificate(load("root.pem"))});
        clientTls.setPeerVerifyMode(QSslSocket::VerifyPeer);
        request.setSslConfiguration(clientTls);

        QList<QByteArray> messages;
        std::unique_ptr<QWebSocket> peer;
        connect(
            &server,
            &QWebSocketServer::newConnection,
            &server,
            [&]
            {
                peer.reset(server.nextPendingConnection());
                connect(
                    peer.get(),
                    &QWebSocket::binaryMessageReceived,
                    &server,
                    [&](const QByteArray& message)
                    { messages.append(message); });
            });
        Media media;
        media.mountMegaRac(request, "media-fixture-token", image.fileName());
        QTRY_VERIFY(peer);
        QCOMPARE(peer->subprotocol(), QString("binary"));
        QTRY_COMPARE(messages.size(), 2);
        const auto auth = messages.takeFirst();
        QCOMPARE(quint8(auth[41]), 0xf2U);
        QCOMPARE(auth.mid(63, 19), QByteArray("media-fixture-token"));
        const auto info = messages.takeFirst();
        QCOMPARE(quint8(info[41]), 0xf8U);
        QVERIFY(info.mid(66).startsWith("fixture.iso"));

        const auto packet = [](quint8 opcode, qsizetype size)
        {
            QByteArray bytes(size, 0);
            bytes.replace(0, 8, "IUSB    ");
            bytes[8] = 1;
            bytes[10] = 32;
            bytes[23] = 2;
            bytes[41] = char(opcode);
            qToLittleEndian(quint32(size - 32), bytes.data() + 12);
            return bytes;
        };
        auto ack = packet(0xf1, 63);
        ack[8] = ack[10] = 0;
        ack[62] = 1;
        peer->sendBinaryMessage(ack.first(20));
        peer->sendBinaryMessage(ack.sliced(20));
        QTRY_VERIFY(media.status().startsWith("Mounted:"));

        peer->sendBinaryMessage(packet(0x25, 61));
        QTRY_COMPARE(messages.size(), 1);
        auto capacity = messages.takeFirst();
        QCOMPARE(capacity.sliced(61), QByteArray::fromHex("0000000000000800"));

        auto read = packet(0xa8, 61);
        qToLittleEndian(quint32(42), read.data() + 36);
        read[47] = 1;   // AMI READ(12) uses a little-endian sector count.
        peer->sendBinaryMessage(read);
        QTRY_COMPARE(messages.size(), 1);
        const auto response = messages.takeFirst();
        QCOMPARE(qFromLittleEndian<quint32>(response.constData() + 36), 42U);
        QCOMPARE(quint8(response[53]), 0U);
        QCOMPARE(qFromLittleEndian<quint32>(response.constData() + 57), 2048U);
        QCOMPARE(response.sliced(61), sector);

        media.unmount();
        QTRY_COMPARE(messages.size(), 1);
        const auto detach = messages.takeFirst();
        QCOMPARE(quint8(detach[41]), 0xf7U);
        QCOMPARE(quint8(detach[23]), 2U);
        peer->close();
        QTRY_VERIFY(!media.busy());
    }

    void concurrentSessionsRecoverStalledVideo()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Session first, second;
        for (auto* session: {&first, &second}) {
            session->setStreaming(true, 0, 1);
            session->open(
                {{"host", "127.0.0.1"},
                 {"user", "u"},
                 {"password", "p"},
                 {"autoArm", false},
                 {"tls", false},
                 {"port", server.serverPort()}});
            QTRY_VERIFY(server.hasPendingConnections());
            auto* peer = server.nextPendingConnection();
            peer->write("RFB 003.008\n");
            QTRY_VERIFY(peer->bytesAvailable() >= 12);
            peer->readAll();
            peer->write(QByteArray::fromHex("0110"));
            QTRY_VERIFY(peer->bytesAvailable() >= 1);
            peer->readAll();
            peer->write(QByteArray(24, 0));
            QTRY_VERIFY(peer->bytesAvailable() >= 48);
            peer->readAll();
            peer->write(QByteArray(4, 0));
            QTRY_VERIFY(peer->bytesAvailable() >= 1);
            peer->readAll();
            QByteArray init(36, 0);
            put16(init, 0, 2);
            put16(init, 2, 2);
            peer->write(init);
            QTRY_VERIFY(session->connected());
            QTRY_VERIFY(peer->bytesAvailable() >= 17);
            peer->readAll();
            QSignalSpy frames(session, &Session::frameReady);
            peer->write(frameMessage(hermon(2, 2, 0x1f), 2, 2));
            QTRY_COMPARE(frames.size(), 1);
            QTRY_VERIFY(peer->bytesAvailable() >= 10);
            QVERIFY(peer->readAll().contains(updateRequest({2, 2}, true)));
            // Withhold the incremental reply but keep sending valid power
            // replies.
            QTimer replies;
            replies.setInterval(100);
            connect(
                &replies,
                &QTimer::timeout,
                peer,
                [peer] { peer->write(QByteArray::fromHex("37000000")); });
            replies.start();
            QByteArray requests;
            const auto receivedFullRequest = [&]
            {
                requests += peer->readAll();
                return requests.contains(updateRequest({2, 2}, false));
            };
            QTRY_VERIFY_WITH_TIMEOUT(receivedFullRequest(), 5000);
            peer->write(frameMessage(hermon(2, 2, 0x7c00), 2, 2));
            QTRY_COMPARE(frames.size(), 2);
            QCOMPARE(
                qvariant_cast<QImage>(frames.last()[0]).pixel(0, 0),
                qRgb(248, 0, 0));
            session->setStreaming(true, 0, 0);
            QTRY_VERIFY(peer->bytesAvailable() >= 10);
            peer->readAll();
            session->setDuplicateEndpoint(true);
            QTRY_VERIFY(peer->bytesAvailable() >= 10);
            QVERIFY(peer->readAll().contains(updateRequest({2, 2}, false)));
            peer->write(frameMessage(hermon(2, 2, 0x1f), 2, 2));
            QTRY_COMPARE(frames.size(), 3);
            QTRY_VERIFY(peer->bytesAvailable() >= 10);
            QVERIFY(peer->readAll().contains(updateRequest({2, 2}, false)));
            session->setDuplicateEndpoint(false);
            QTRY_VERIFY(peer->bytesAvailable() >= 10);
            peer->readAll();   // One resync full frame.
            peer->write(frameMessage(hermon(2, 2, 0x7c00), 2, 2));
            QTRY_COMPARE(frames.size(), 4);
            QTRY_VERIFY(peer->bytesAvailable() >= 10);
            QVERIFY(peer->readAll().contains(updateRequest({2, 2}, true)));
        }
        QVERIFY(first.connected());
        QVERIFY(second.connected());
    }

    void fragmentedSession_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("server-default") << 0;
        QTest::newRow("explicit-444") << 444;
    }

    void fragmentedSession()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Session s;
        QSignalSpy frames(&s, &Session::frameReady);
        QCOMPARE(s.information(), s.status());
        QFETCH(int, mode);
        if (mode) {
            s.setDisplay(11, mode);
        }
        s.open(
            {{"host", "127.0.0.1"},
             {"user", "u"},
             {"password", "p"},
             {"autoArm", false},
             {"tls", false},
             {"port", server.serverPort()}});
        QTRY_VERIFY(server.hasPendingConnections());
        auto* peer = server.nextPendingConnection();
        peer->write("RFB 003.");
        QTest::qWait(5);
        QCOMPARE(peer->bytesAvailable(), 0);
        peer->write("008\n");
        QTRY_VERIFY(peer->bytesAvailable() >= 12);
        QCOMPARE(peer->read(12), QByteArray("RFB 003.008\n"));
        peer->write(QByteArray::fromHex("0110"));
        QTRY_VERIFY(peer->bytesAvailable() >= 1);
        QCOMPARE(peer->read(1), QByteArray(1, 16));
        peer->write(QByteArray(23, 0));
        QTest::qWait(5);
        QCOMPARE(peer->bytesAvailable(), 0);
        peer->write(QByteArray(1, 0));
        QTRY_VERIFY(peer->bytesAvailable() >= 48);
        QCOMPARE(peer->read(48), credentials("u", "p"));
        peer->write(QByteArray(4, 0));
        QTRY_VERIFY(peer->bytesAvailable() >= 1);
        QCOMPARE(peer->read(1), QByteArray(1, 0));
        QByteArray init(36, 0);
        put16(init, 0, 2);
        put16(init, 2, 2);
        peer->write(init.first(35));
        QTest::qWait(5);
        QVERIFY(!s.connected());
        peer->write(init.last(1));
        QTRY_VERIFY(s.connected());
        const auto startup = consoleStartup() +
                             (mode ? displaySettings(11, mode) : QByteArray()) +
                             updateRequest({2, 2}, false);
        QTRY_VERIFY(peer->bytesAvailable() >= startup.size());
        QCOMPARE(peer->readAll(), startup);
        // Discovering an existing tab while the startup frame is pending
        // must not put another request ahead of the display change.
        s.setDuplicateEndpoint(true);
        s.setDisplay(6, 422);
        QTRY_VERIFY(peer->bytesAvailable() >= 15);
        QCOMPARE(
            peer->readAll(),
            displaySettings(6, 422) + updateRequest({2, 2}, false));
        s.setDisplay(6, 0);
        const auto update = frameMessage(hermon(2, 2, 0x1f), 2, 2);
        peer->write(update.first(update.size() - 1));
        QTest::qWait(5);
        QCOMPARE(frames.size(), 0);
        QCOMPARE(peer->bytesAvailable(), 0);
        peer->write(update.last(1));
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(
            qvariant_cast<QImage>(frames[0][0]).pixel(0, 0),
            qRgb(0, 0, 248));
        QVERIFY(s.information().contains(
            QString("127.0.0.1:%1").arg(server.serverPort())));
        QVERIFY(s.information().contains("Plain TCP"));
        QVERIFY(s.displayPreferencesAvailable());
        s.key(0xe0, true);
        s.releaseInput();
        QTRY_VERIFY(peer->bytesAvailable() >= 36);
        const auto tx = peer->readAll();
        QVERIFY(tx.contains(keyEvent(0xe0, true) + keyEvent(0xe0, false)));
        QByteArray deny(265, 0);
        deny[0] = 0x39;
        put32(deny, 1, 1);
        put32(deny, 5, 4);
        peer->write(deny);
        QTRY_VERIFY(s.status().contains("view only"));
        peer->readAll();
        s.key(4, true);
        QTest::qWait(5);
        QVERIFY(!peer->readAll().contains(keyEvent(4, true)));
        // The native ATEN client treats (1, 1) as an explicit control grant.
        put32(deny, 5, 1);
        deny.replace(9, 7, "1 ADMIN");
        peer->write(deny);
        QTRY_VERIFY(s.status().contains("controlling"));
        QCOMPARE(s.users(), QStringList{"1 ADMIN"});
        s.key(4, true);
        s.key(4, false);
        QTRY_VERIFY(peer->bytesAvailable() >= keyEvent(4, true).size() * 2);
        QVERIFY(
            peer->readAll().contains(keyEvent(4, true) + keyEvent(4, false)));
        // Reject a hostile payload length before allocating or waiting for its
        // body.
        QByteArray huge(24, 0);
        put16(huge, 2, 1);
        put32(huge, 20, 0xffffffff);
        peer->write(huge);
        QTRY_VERIFY(!s.busy());
        QVERIFY(s.status().contains("too large"));
        QVERIFY(s.users().isEmpty());
    }

    void supermicroCgiFallback()
    {
        if (QSslSocket::activeBackend() != "openssl") {
            QSKIP("TLS alert fixture requires OpenSSL");
        }
        Session session;
        WebBmc bmc;
        QFile pfx(":/resources/client.pfx");
        QVERIFY(pfx.open(QIODevice::ReadOnly));
        QVERIFY(QSslCertificate::importPkcs12(&pfx, &bmc.key, &bmc.cert));
        PinnedConsole java;
        QFile cert(":/tls/tests/certificates/leaf.pem"),
            key(":/tls/tests/certificates/leaf.key");
        QVERIFY(
            cert.open(QIODevice::ReadOnly) && key.open(QIODevice::ReadOnly));
        java.cert = java.trusted = QSslCertificate(cert.readAll());
        java.key = QSslKey(key.readAll(), QSsl::Rsa);
        QVERIFY(java.listen(QHostAddress::LocalHost));
        QWebSocketServer console("fixture", QWebSocketServer::NonSecureMode);
        bmc.console = &console;
        bmc.cgiViewer = true;
        bmc.consolePort = java.serverPort();
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        session.open(
            {{"host", "127.0.0.1"},
             {"webPort", bmc.serverPort()},
             {"user", "admin"},
             {"password", "password"},
             {"allowUntrusted", true},
             {"autoReconnect", false}});
        QTRY_VERIFY(console.hasPendingConnections() || !session.busy());
        QVERIFY2(console.hasPendingConnections(), qPrintable(session.status()));
        QCOMPARE(java.connections, 2);
        QCOMPARE(bmc.redfishLogins, 0);
        std::unique_ptr<QWebSocket> peer(console.nextPendingConnection());
        peer->sendBinaryMessage(
            "RFB 003.008\n" + QByteArray::fromHex("0110") + QByteArray(28, 0));
        QByteArray init(36, 0);
        put16(init, 0, 2);
        put16(init, 2, 2);
        peer->sendBinaryMessage(init);
        QTRY_VERIFY(session.connected());
        QVERIFY(session.atenControls() && !session.mediaControls());
        QVERIFY(session.sharedIsoControls());
        session.setSharedIsoMounted(true);
        QVERIFY(session.sharedIsoBusy());
        session.setSharedIsoMounted(false);   // Ignore overlapping commands.
        QTRY_VERIFY(!session.sharedIsoBusy());
        QCOMPARE(session.sharedIsoStatus(), "BMC share mounted");
        QCOMPARE(
            bmc.shareRequests,
            QList<QByteArray>({"op=mount_iso", "op=vm_status"}));
        session.setSharedIsoMounted(false);
        QTRY_VERIFY(!session.sharedIsoBusy());
        QCOMPARE(session.sharedIsoStatus(), "BMC share ejected");
        QVERIFY(!bmc.sharedMounted);
        bmc.invalidShareStatus = true;
        session.setSharedIsoMounted(true);
        QTRY_VERIFY(!session.sharedIsoBusy());
        QVERIFY(session.sharedIsoStatus().contains("Could not confirm"));
        bmc.invalidShareStatus = false;
        session.setSharedIsoMounted(false);
        QTRY_VERIFY(bmc.shareRequests.size() >= 7);
        session.close();
        QVERIFY(!session.sharedIsoControls());
        QVERIFY(session.sharedIsoStatus().isEmpty());
        QVERIFY(!session.sharedIsoBusy());
        Session::waitForShutdown({&session});
        QCOMPARE(bmc.logouts, 1);
    }

    void openBmcCapture_data()
    {
        QTest::addColumn<bool>("live");
        QTest::addColumn<int>("timeout");
        QTest::newRow("live JPEG after raw splash") << true << 8;
        QTest::newRow("raw standby only") << false << 8;
        QTest::newRow("short timeout during standby") << false << 2;
    }

    void openBmcCapture()
    {
        QFETCH(bool, live);
        QFETCH(int, timeout);
        WebBmc bmc;
        QWebSocketServer console("fixture", QWebSocketServer::NonSecureMode);
        QVERIFY(bmc.listenOpenBmc(console));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto output = tmp.filePath("capture.bmp");
        QProcess capture;
        capture.start(
            QCoreApplication::applicationDirPath() + "/qatention-cli",
            {"--host",
             "127.0.0.1",
             "--web-port",
             QString::number(bmc.serverPort()),
             "--user",
             "admin",
             "--output",
             output,
             "--timeout",
             QString::number(timeout)});
        QVERIFY(capture.waitForStarted());
        capture.write("password\n");
        capture.closeWriteChannel();
        QTRY_VERIFY(console.hasPendingConnections());
        std::unique_ptr<QWebSocket> peer(console.nextPendingConnection());
        QSignalSpy sent(peer.get(), &QWebSocket::binaryMessageReceived);
        peer->sendBinaryMessage("RFB 003.008\n" + QByteArray::fromHex("0101"));
        QTRY_COMPARE(sent.size(), 2);
        QByteArray init(24, 0);
        put16(init, 0, 2);
        put16(init, 2, 2);
        peer->sendBinaryMessage(QByteArray(4, 0) + init);
        QTRY_COMPARE(
            sent.last()[0].toByteArray(),
            updateRequest({2, 2}, false));
        QByteArray rect =
            QByteArray::fromHex("00000001000000000002000200000000");
        peer->sendBinaryMessage(rect + QByteArray(16, 0));
        QTRY_COMPARE(sent.last()[0].toByteArray(), updateRequest({2, 2}, true));
        // The second raw update replaces the splash, but live video
        // still takes priority if it follows.
        sent.clear();
        peer->sendBinaryMessage(
            rect + QByteArray::fromHex("0000ff00").repeated(4));
        QTRY_VERIFY(!sent.isEmpty());
        QCOMPARE(sent.last()[0].toByteArray(), updateRequest({2, 2}, true));
        QVERIFY(!QFile::exists(output));
        if (live) {
            QImage green(2, 2, QImage::Format_RGB32);
            green.fill(Qt::green);
            QBuffer jpeg;
            QVERIFY(jpeg.open(QIODevice::WriteOnly));
            QVERIFY(green.save(&jpeg, "JPEG"));
            const auto n = quint32(jpeg.size());
            QVERIFY(n >= 128 && n < 16384);
            rect[15] = 7;
            rect += char(0x90);
            rect += char(128U | (n & 127U));
            rect += char(n >> 7U);
            peer->sendBinaryMessage(rect + jpeg.data());
        }
        QTRY_COMPARE(capture.state(), QProcess::NotRunning);
        QCOMPARE(capture.exitStatus(), QProcess::NormalExit);
        QVERIFY2(
            capture.exitCode() == 0,
            capture.readAllStandardError().constData());
        QCOMPARE(bmc.logouts, 1);
        QImage saved(output);
        QCOMPARE(saved.size(), QSize(2, 2));
        auto pixel = saved.pixelColor(0, 0);
        QVERIFY(live ? pixel.green() > 230 : pixel.blue() == 255);
    }

    void supermicroOpenBmc()
    {
        Session session;
        WebBmc bmc;
        QWebSocketServer console("fixture", QWebSocketServer::NonSecureMode);
        QVERIFY(bmc.listenOpenBmc(console));
        const QVariantMap options{
            {"host", "127.0.0.1"},
            {"webPort", bmc.serverPort()},
            {"user", "admin"},
            {"password", "password"},
            {"allowUntrusted", true},
            {"autoReconnect", false}};
        QSignalSpy diagnostics(&session, &Session::diagnostic);
        session.open(options);
        QTRY_VERIFY(console.hasPendingConnections() || !session.busy());
        QVERIFY2(console.hasPendingConnections(), qPrintable(session.status()));
        std::unique_ptr<QWebSocket> peer(console.nextPendingConnection());
        QCOMPARE(peer->requestUrl().path(), "/page/kvm/0");
        QVERIFY(peer->request().rawHeader("Cookie").contains(
            "IKVM-SESS=viewerCookie"));
        QSignalSpy sent(peer.get(), &QWebSocket::binaryMessageReceived);
        peer->sendBinaryMessage("RFB 003.008\n" + QByteArray::fromHex("0101"));
        QTRY_COMPARE(sent.size(), 2);
        QCOMPARE(sent[1][0].toByteArray(), QByteArray(1, 1));
        QByteArray init(24, 0);
        put16(init, 0, 2);
        put16(init, 2, 2);
        peer->sendBinaryMessage(QByteArray(4, 0) + init);
        QTRY_COMPARE(session.hostPower(), 0);
        QVERIFY(
            session.connected() && !session.atenControls() &&
            session.mediaControls());
        QVERIFY(!session.sharedIsoControls());
        QTRY_COMPARE(
            sent.last()[0].toByteArray(),
            updateRequest(QSize(2, 2), false));
        QSignalSpy frames(&session, &Session::frameReady);
        QByteArray rect =
            QByteArray::fromHex("00000001000000000002000200000000");
        peer->sendBinaryMessage(
            rect + QByteArray::fromHex("00ff0000").repeated(4));
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(
            frames.last()[0].value<QImage>().pixelColor(0, 0).green(),
            255);
        QTRY_COMPARE(
            sent.last()[0].toByteArray(),
            updateRequest(QSize(2, 2), true));
        QImage blue(2, 2, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        QBuffer jpeg;
        QVERIFY(jpeg.open(QIODevice::WriteOnly));
        QVERIFY(blue.save(&jpeg, "JPEG"));
        const auto n = quint32(jpeg.size());
        QVERIFY(n >= 128 && n < 16384);
        rect[15] = 7;
        rect += char(0x90);
        rect += char(128U | (n & 127U));
        // A raw X14 frame can be followed by extra zero bytes. Split
        // inside the next RFB header and again in the Tight length.
        peer->sendBinaryMessage(QByteArray(10307, 0) + rect.first(1));
        peer->sendBinaryMessage(rect.mid(1, 8));
        peer->sendBinaryMessage(rect.mid(9));
        peer->sendBinaryMessage(QByteArray(1, char(n >> 7U)) + jpeg.data());
        QTRY_COMPARE(frames.size(), 2);
        QVERIFY(frames.last()[0].value<QImage>().pixelColor(0, 0).blue() > 230);
        session.setStreaming(false, 100, 5);
        session.key(0x2c, true);
        session.pointer(1, 1, 1);
        QTRY_COMPARE(
            sent.last()[0].toByteArray(),
            QByteArray::fromHex("050100010001"));
        QCOMPARE(
            sent[sent.size() - 2][0].toByteArray(),
            QByteArray::fromHex("0401000000000020"));
        QTemporaryDir tmp;
        QFile iso(tmp.filePath("test.iso"));
        QVERIFY(iso.open(QIODevice::WriteOnly));
        QCOMPARE(iso.write("test"), 4);
        iso.close();
        Media media;
        std::unique_ptr<QWebSocket> disk;
        QList<QByteArray> storage;
        connect(
            &console,
            &QWebSocketServer::newConnection,
            &media,
            [&]
            {
                disk.reset(console.nextPendingConnection());
                connect(
                    disk.get(),
                    &QWebSocket::binaryMessageReceived,
                    &media,
                    [&](const QByteArray& data) { storage.append(data); });
            });
        session.mountMedia(media, iso.fileName());
        QTRY_VERIFY(disk);
        QCOMPARE(disk->requestUrl().path(), "/page/vm/0/0");
        QTRY_COMPARE(storage.size(), 1);
        QCOMPARE(
            storage[0],
            QByteArray("NBDMAGICIHAVEOPT") + QByteArray::fromHex("0003"));
        disk->sendBinaryMessage(
            QByteArray::fromHex("0000000349484156454f50540000000700000000"));
        disk->sendBinaryMessage(
            QByteArray("IHAVEOPT") + QByteArray::fromHex("0000000100000000"));
        QTRY_COMPARE(storage.size(), 3);
        QCOMPARE(storage.last(), QByteArray::fromHex("00000000000000040003"));
        QByteArray read = QByteArray::fromHex(
            "25609513000000000102030405060708000000000000000000000004");
        disk->sendBinaryMessage(read.first(18));
        disk->sendBinaryMessage(read.mid(18));
        QTRY_COMPARE(storage.size(), 4);
        QCOMPARE(
            storage.last(),
            QByteArray::fromHex("67446698000000000102030405060708") + "test");
        read[16] = char(255);
        disk->sendBinaryMessage(read);
        QTRY_COMPARE(storage.size(), 5);
        QCOMPARE(be32(storage.last(), 4), 22U);
        read[7] = 1;
        disk->sendBinaryMessage(read);
        QTRY_VERIFY(!media.busy());
        peer->sendBinaryMessage(
            rect + QByteArray(1, char(n >> 7U)) + QByteArray(n, 0));
        QTRY_VERIFY(!session.busy());
        QTRY_COMPARE(bmc.logouts, 1);
        for (const auto& event: diagnostics) {
            QVERIFY(!event.first().toByteArray().contains("viewer1234"));
            QVERIFY(!event.first().toByteArray().contains("viewerCookie"));
        }
        bmc.viewer += "#fragment";
        session.open(options);
        QTRY_VERIFY(!session.busy());
        QVERIFY(session.status().contains("local HTML5"));
        QTRY_COMPARE(bmc.logouts, 2);
    }

    void supermicroRedfish()
    {
        Session session;
        WebBmc bmc;
        QFile pfx(":/resources/client.pfx");
        QVERIFY(pfx.open(QIODevice::ReadOnly));
        QVERIFY(QSslCertificate::importPkcs12(&pfx, &bmc.key, &bmc.cert));
        QWebSocketServer console("fixture", QWebSocketServer::NonSecureMode);
        console.setSupportedSubprotocols({"binary"});
        bmc.console = &console;
        bmc.loginError = 400;
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        const QVariantMap options{
            {"host", "127.0.0.1"},
            {"webPort", bmc.serverPort()},
            {"user", "admin"},
            {"password", "password"},
            {"allowUntrusted", true},
            {"autoReconnect", false}};
        QSignalSpy diagnostics(&session, &Session::diagnostic);
        session.open(options);
        QTRY_VERIFY(console.hasPendingConnections() || !session.busy());
        QVERIFY2(console.hasPendingConnections(), qPrintable(session.status()));
        QVERIFY(bmc.validToken);
        std::unique_ptr<QWebSocket> peer(console.nextPendingConnection());
        QCOMPARE(peer->subprotocol(), "binary");
        QSignalSpy packets(peer.get(), &QWebSocket::binaryMessageReceived);
        peer->sendBinaryMessage("RFB 003.");
        peer->sendBinaryMessage(
            "008\n" + QByteArray::fromHex("0110") + QByteArray(24, 0));
        QTRY_COMPARE(packets.size(), 3);
        QCOMPARE(packets[2][0].toByteArray(), bmc.ticket + QByteArray(25, 0));
        QByteArray init(36, 0);
        put16(init, 0, 2);
        put16(init, 2, 2);
        peer->sendBinaryMessage(QByteArray(4, 0) + init);
        QTRY_VERIFY(session.connected());
        QVERIFY(session.information().contains("Supermicro (WSS)"));
        QVERIFY(session.mediaControls());
        QVERIFY(!session.sharedIsoControls());
        QSignalSpy frames(&session, &Session::frameReady);
        const auto update = frameMessage(hermon(2, 2, 0x1f), 2, 2);
        peer->sendBinaryMessage(update.first(15));
        peer->sendBinaryMessage(update.mid(15));
        QTRY_COMPARE(frames.size(), 1);
        session.key(4, true);
        session.key(4, false);
        QTRY_VERIFY(packets.last()[0].toByteArray() == keyEvent(4, false));
        QTemporaryDir dir;
        QFile iso(dir.filePath("test.iso"));
        QVERIFY(iso.open(QIODevice::WriteOnly));
        iso.write(QByteArray(2048, 'Z'));
        iso.close();
        QList<QByteArray> storage;
        QWebSocket* data = nullptr;
        QObject fixture;
        // The client may send its first packet before the event loop returns.
        connect(
            &console,
            &QWebSocketServer::newConnection,
            &fixture,
            [&]
            {
                data = console.nextPendingConnection();
                data->setParent(&fixture);
                QCOMPARE(data->requestUrl().path(), "/vm");
                connect(
                    data,
                    &QWebSocket::binaryMessageReceived,
                    &fixture,
                    [&](const QByteArray& packet) { storage.append(packet); });
            });
        Media media;
        session.probeMedia(media);
        QTRY_COMPARE(storage.size(), 1);
        QCOMPARE(storage.takeFirst(), mediaControl(8));
        data->sendBinaryMessage(
            mediaControl(9, QByteArray::fromHex("03ffffff")));
        QTRY_VERIFY(!media.busy());
        QVERIFY(media.status().contains("Slot 2: empty"));
        session.mountMedia(media, iso.fileName());
        QTRY_VERIFY(!storage.isEmpty() || !media.busy());
        QVERIFY2(!storage.isEmpty(), qPrintable(media.status()));
        QCOMPARE(storage.takeFirst(), mediaControl(8));
        data->sendBinaryMessage(
            mediaControl(9, QByteArray::fromHex("03ffffff")));
        QTRY_COMPARE(storage.size(), 1);
        QCOMPARE(storage.takeFirst(), mediaControl(10));
        data->sendBinaryMessage(mediaControl(11));
        QTRY_COMPARE(storage.size(), 1);
        const auto attach = storage.first();
        QCOMPARE(attach.size(), 226);
        QCOMPARE(attach.mid(8, 15) + attach.mid(24, 9), bmc.ticket);
        QCOMPARE(quint8(attach[48]), 0xc5);
        data->sendBinaryMessage(mediaControl(2, QByteArray(1, 0)));
        QTRY_COMPARE(storage.size(), 2);
        QCOMPARE(storage.last(), mediaControl(7, mediaDeviceConfiguration()));
        QByteArray command(39, 0);
        command[0] = 0x11;
        command[2] = 2;
        qToLittleEndian<quint32>(31, command.data() + 4);
        command.replace(8, 4, "USBC");
        qToLittleEndian<quint32>(0x1234, command.data() + 12);
        qToLittleEndian<quint32>(2048, command.data() + 16);
        command[20] = char(0x80);
        command[22] = 10;
        command[23] = 0x28;
        command[31] = 1;
        data->sendBinaryMessage(command.first(8));
        data->sendBinaryMessage(command.mid(8));
        QTRY_COMPARE(storage.size(), 4);
        QCOMPARE(storage[2].mid(8), QByteArray(2048, 'Z'));
        QCOMPARE(storage[3].mid(8, 4), "USBS");
        media.unmount();
        QTRY_COMPARE(storage.size(), 5);
        QCOMPARE(storage.last(), mediaControl(5));
        data->sendBinaryMessage(mediaControl(6));
        QTRY_VERIFY(!media.busy());
        session.close();
        Session::waitForShutdown({&session});
        QCOMPARE(bmc.logouts, 1);
        for (const auto& event: diagnostics) {
            const auto text = event.first().toByteArray();
            QVERIFY(!text.contains(bmc.ticket));
            QVERIFY(!text.contains(bmc.viewer));
            QVERIFY(!text.contains("redfish-test-token"));
        }

        bmc.vendor = "Other";
        session.open(options);
        QTRY_VERIFY(!session.busy());
        QCOMPARE(bmc.redfishLogins, 1);
        bmc.vendor = "Supermicro";
        bmc.viewer = "https://example.invalid/redfish/fixture.IKVM";
        session.open(options);
        QTRY_VERIFY(!session.busy());
        QVERIFY(session.status().contains("local HTML5"));
        QTRY_COMPARE(bmc.logouts, 2);
        bmc.viewer = "/redfish/fixture.IKVM";
        bmc.ticket = "short";
        session.open(options);
        QTRY_VERIFY(!session.busy());
        QVERIFY(session.status().contains("console ticket"));
        QTRY_COMPARE(bmc.logouts, 3);
    }

    void acceptedCertificateDoesNotMaskHttpError()
    {
        Session session;
        WebBmc bmc;
        QFile pfx(":/resources/client.pfx");
        QVERIFY(pfx.open(QIODevice::ReadOnly));
        QVERIFY(QSslCertificate::importPkcs12(&pfx, &bmc.key, &bmc.cert));
        bmc.loginError = 403;
        QVERIFY(bmc.listen(QHostAddress::LocalHost));
        session.open(
            {{"host", "127.0.0.1"},
             {"webPort", bmc.serverPort()},
             {"user", "admin"},
             {"password", "password"},
             {"allowUntrusted", true},
             {"autoReconnect", false}});
        QTRY_VERIFY(!session.busy());
        QVERIFY2(
            session.status().contains("HTTP 403"),
            qPrintable(session.status()));
    }

    void reconnectFreshTokensAndCancel()
    {
        Session s;   // Initializes the bundled certificate resource.
        WebBmc web;
        QFile pfx(":/resources/client.pfx");
        QVERIFY(pfx.open(QIODevice::ReadOnly));
        QVERIFY(QSslCertificate::importPkcs12(&pfx, &web.key, &web.cert));
        QVERIFY(web.listen(QHostAddress::LocalHost));
        QTcpServer console;
        QVERIFY(console.listen(QHostAddress::LocalHost));
        web.consolePort = console.serverPort();
        auto options = QVariantMap{
            {"host", "127.0.0.1"},
            {"user", "admin"},
            {"password", "password"},
            {"webPort", web.serverPort()},
            {"allowUntrusted", true}};
        auto handshake = [&](QTcpSocket* peer, int login)
        {
            peer->write("RFB 003.008\n");
            QTRY_VERIFY(peer->bytesAvailable() >= 12);
            peer->readAll();
            peer->write(QByteArray::fromHex("0110") + QByteArray(24, 0));
            QTRY_VERIFY(peer->bytesAvailable() >= 49);
            QCOMPARE(
                peer->readAll().mid(1),
                credentials("token" + QString::number(login), "pass"));
            QByteArray init(36, 0);
            put16(init, 0, 2);
            put16(init, 2, 2);
            peer->write(QByteArray(4, 0) + init);
            QTRY_VERIFY(s.connected());
        };
        auto untrustedOptions = options;
        untrustedOptions["allowUntrusted"] = false;
        s.open(untrustedOptions);
        QTRY_VERIFY(!s.busy());
        QVERIFY(s.status().contains("HTTPS certificate validation failed"));
        QCOMPARE(web.logins, 0);
        s.open(options);
        QTRY_VERIFY(console.hasPendingConnections());
        auto* peer = console.nextPendingConnection();
        handshake(peer, 1);
        s.setKeepMedia(true);
        peer->abort();
        QTRY_VERIFY(s.status().contains("reconnect 1/30"));
        QTRY_VERIFY_WITH_TIMEOUT(console.hasPendingConnections(), 7000);
        peer = console.nextPendingConnection();
        handshake(peer, 2);
        QCOMPARE(web.logins, 2);
        QCOMPARE(
            web.logouts,
            0);   // A mounted ISO keeps the previous web login alive.
        QVERIFY(s.logoutPending());
        peer->abort();
        QTRY_VERIFY(s.status().contains("reconnect 2/30"));
        // Only the original ISO owner can remain logged in.
        QTRY_COMPARE(web.logouts, 1);
        QCOMPARE(web.loggedOutCookies, QList<QByteArray>{"SID=2"});
        QVERIFY(s.logoutPending());
        QTimer::singleShot(50, &s, [&s] { s.setKeepMedia(false); });
        Session::waitForShutdown({&s});
        QVERIFY(!s.logoutPending());
        QCOMPARE(web.logouts, 2);
        QCOMPARE(web.loggedOutCookies.last(), QByteArray("SID=1"));
        s.close();
        QTest::qWait(5200);
        QCOMPARE(web.logins, 2);
        QCOMPARE(s.status(), QString("Disconnected"));
        // A new session that loses its transport must stop if web
        // authentication is rejected.
        s.open(options);
        QTRY_VERIFY(console.hasPendingConnections());
        peer = console.nextPendingConnection();
        handshake(peer, 3);
        web.reject = true;
        peer->abort();
        QTRY_VERIFY_WITH_TIMEOUT(!s.busy(), 7000);
        QVERIFY(s.status().contains("check credentials"));
        const int attempts = web.logins;
        QTest::qWait(2200);
        QCOMPARE(web.logins, attempts);
    }

    void paletteAndPlaneFrames()
    {
        Decoder d;
        d.resize({8, 1});
        QByteArray palette(1034 + 8, 0);
        palette[0] = 1;
        palette[1] = 1;
        put32(palette, 6, palette.size());
        for (int i = 0; i < 256; ++i) {
            palette[10 + 4 * i] = char(i);
            palette[11 + 4 * i] = char(i * 2);
            palette[12 + 4 * i] = char(i * 3);
        }
        for (int i = 0; i < 8; ++i) {
            palette[1034 + i] = char(i);
        }
        QVERIFY(d.decode(palette, 0));
        QCOMPARE(d.image().pixel(7, 0), qRgb(21, 14, 7));
        auto packet = [](int type, const QByteArray& planes, bool full)
        {
            QByteArray body(4, 0);
            qToLittleEndian<quint32>(planes.size(), body.data());
            body += planes;
            if (!full) {
                body = QByteArray::fromHex("0100000008010000") + body;
            }
            QByteArray p(10, 0);
            p[0] = full ? 1 : 0;
            p[1] = char(type);
            p += body;
            put32(p, 6, p.size());
            return p;
        };
        QByteArray planes(32, 0);
        planes[15] = 4;
        planes[0] = 1;
        planes[24] = 1;
        QVERIFY(d.decode(packet(4, planes, true), 0));
        QCOMPARE(d.image().pixel(0, 0), qRgb(128, 128, 0));
        QCOMPARE(d.image().pixel(2, 0), qRgb(0, 0, 1));
        QVERIFY(d.decode(packet(4, planes, false), 0));
        QCOMPARE(d.image().pixel(2, 0), qRgb(0, 0, 1));
        planes = QByteArray(16, 0);
        planes[0] = 1;
        planes[15] = 1;
        QVERIFY(d.decode(packet(2, planes, true), 0));
        QCOMPARE(d.image().pixel(0, 0), qRgb(128, 0, 8));
        auto bad = packet(2, planes, true);
        bad[10] = char(0xff);
        QVERIFY_EXCEPTION_THROWN(d.decode(bad, 0), Error);
        bad = packet(4, QByteArray::fromHex("55ff00"), true);
        QVERIFY_EXCEPTION_THROWN(d.decode(bad, 0), Error);
    }

    void mediaProtocolAndScsi()
    {
        QCOMPARE(mediaControl(8).toHex(), QByteArray("0000000800000000"));
        const auto attach = mediaAttach("user", "pass", 0x12345678);
        QCOMPARE(attach.size(), 246);
        QCOMPARE(attach.mid(44, 4).toHex(), QByteArray("78563412"));
        QCOMPARE(
            attach.mid(226),
            QMessageAuthenticationCode::hash(
                attach.first(226),
                "userpass",
                QCryptographicHash::Sha1));
        QCOMPARE(attach.mid(52, 8).toHex(), QByteArray("1212010002000000"));
        QVERIFY_EXCEPTION_THROWN(mediaAttach(QString(16, 'x'), "p", 0), Error);
        QTemporaryDir dir;
        QFile iso(dir.filePath("test.iso"));
        QVERIFY(iso.open(QIODevice::WriteOnly));
        iso.write(QByteArray(2049, 'X'));
        iso.close();
        CdRom cd(iso.fileName());
        QCOMPARE(cd.blocks(), quint64(2));
        QByteArray query(16, 0);
        query[0] = 0x46;
        for (const auto feature: {0, 0x20, 0x28}) {
            put16(query, 2, feature);
            const auto response = cd.execute(query, 512).data;
            QVERIFY(response.size() >= 8);
            QCOMPARE(be32(response, 0), quint32(response.size() - 4));
            QCOMPARE(cd.execute(query, 8).data, response.first(8));
            // Each feature has a four-byte header and an additional length.
            qsizetype offset = 8;
            while (offset < response.size()) {
                QVERIFY(response.size() - offset >= 4);
                offset += 4 + quint8(response.at(offset + 3));
            }
            QCOMPARE(offset, response.size());
        }
        query.fill(0);
        query[0] = 0x52;
        const auto track = cd.execute(query, 512).data;
        QCOMPARE(track.size(), 28);
        QCOMPARE(be16(track, 0), quint16(track.size() - 2));
        QCOMPARE(cd.execute(query, 4).data, track.first(4));
        QByteArray cdb(16, 0);
        cdb[0] = 0x12;
        auto reply = cd.execute(cdb, 36);
        QCOMPARE(reply.status, quint8(0));
        QCOMPARE(reply.data.mid(8), QByteArray("IPMI    Virtual CDROM   3000"));
        cdb[0] = 0x25;
        QCOMPARE(
            cd.execute(cdb, 8).data.toHex(),
            QByteArray("0000000100000800"));
        cdb[0] = 0x28;
        put32(cdb, 2, 1);
        put16(cdb, 7, 1);
        reply = cd.execute(cdb, 2048);
        QCOMPARE(reply.data.size(), 2048);
        QCOMPARE(reply.data[0], 'X');
        QCOMPARE(reply.data.mid(1), QByteArray(2047, 0));
        put32(cdb, 2, 2);
        QCOMPARE(cd.execute(cdb, 2048).status, quint8(1));
        cdb.fill(0);
        cdb[0] = 3;
        reply = cd.execute(cdb, 18);
        QCOMPARE(quint8(reply.data[2]), 5);
        QCOMPARE(quint8(reply.data[12]), 0x21);
        QCOMPARE(quint8(cd.execute(cdb, 18).data[2]), 0);
        cdb.fill(0);
        cdb[0] = 0x43;
        reply = cd.execute(cdb, 20);
        QCOMPARE(
            reply.data.toHex(),
            QByteArray("0012010100140100000000000014aa0000000002"));
        cdb[6] = char(0xaa);
        cdb[1] = 2;
        QCOMPARE(
            cd.execute(cdb, 12).data.toHex(),
            QByteArray("000a01010014aa0000000202"));
        cdb[6] = 3;
        QCOMPARE(cd.execute(cdb, 12).status, quint8(1));
        cdb.fill(0);
        cdb[0] = 0x5a;
        cdb[2] = 0x2a;
        QCOMPARE(cd.execute(cdb, 64).data.size(), 38);
        cdb[0] = 0x12;
        QCOMPARE(cd.execute(cdb, 0).data.size(), 0);
        QCOMPARE(cd.execute(cdb, 0xffffffff).status, quint8(1));
        cdb[0] = 0x2a;
        QCOMPARE(
            cd.execute(cdb, 2048).status,
            quint8(1));   // Never write to the ISO.
    }

    void mediaHandshakeReadAndDetach()
    {
        QTemporaryDir dir;
        QFile iso(dir.filePath("test.iso"));
        QVERIFY(iso.open(QIODevice::WriteOnly));
        iso.write(QByteArray(2048, 'Z'));
        iso.close();
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Launch l;
        l.host = "127.0.0.1";
        l.user = "u";
        l.password = "p";
        l.tls = false;
        l.mediaPort = server.serverPort();
        Media m;
        m.mount(l, false, iso.fileName());
        QTRY_VERIFY(server.hasPendingConnections());
        auto* health = server.nextPendingConnection();
        QTRY_VERIFY(health->bytesAvailable() >= 8);
        QCOMPARE(health->readAll(), mediaControl(8));
        health->write(mediaControl(9, QByteArray::fromHex("03ffffff")));
        QTRY_VERIFY(server.hasPendingConnections());
        auto* init = server.nextPendingConnection();
        QTRY_VERIFY(init->bytesAvailable() >= 8);
        QCOMPARE(init->readAll(), mediaControl(10));
        init->write(mediaControl(11));
        QTRY_VERIFY(server.hasPendingConnections());
        auto* data = server.nextPendingConnection();
        QTRY_VERIFY(server.hasPendingConnections());
        health = server.nextPendingConnection();
        QTRY_VERIFY(health->bytesAvailable() >= 8);
        QCOMPARE(health->readAll(), mediaControl(8));
        health->write(mediaControl(9, QByteArray::fromHex("03ffffff")));
        QTRY_VERIFY(data->bytesAvailable() >= 246);
        QCOMPARE(data->read(246).size(), 246);
        auto accepted = mediaControl(2, QByteArray(1, 0));
        data->write(accepted.first(7));
        QTest::qWait(5);
        QVERIFY(!m.status().startsWith("Mounted:"));
        data->write(accepted.mid(7));
        QTRY_VERIFY(m.status().startsWith("Mounted:"));
        QTRY_VERIFY(data->bytesAvailable() >= 16);
        QCOMPARE(
            data->readAll(),
            mediaControl(7, QByteArray::fromHex("0503011002200330")));
        QByteArray command(39, 0);
        command[0] = 0x11;
        command[2] = 2;
        qToLittleEndian<quint32>(31, command.data() + 4);
        command.replace(8, 4, "USBC");
        qToLittleEndian<quint32>(0x1234, command.data() + 12);
        qToLittleEndian<quint32>(2048, command.data() + 16);
        command[20] = char(0x80);
        command[22] = 10;
        command[23] = 0x28;
        command[31] = 1;
        data->write(command);
        QTRY_VERIFY(data->bytesAvailable() >= 2077);
        auto response = data->readAll();
        QCOMPARE(response.mid(8, 2048), QByteArray(2048, 'Z'));
        QCOMPARE(response.mid(2064, 4), QByteArray("USBS"));
        QCOMPARE(quint8(response.last(1)[0]), 0);
        // The media channel does not depend on a video Session lifetime.
        {
            Session video;
            video.close();
        }
        QVERIFY(m.busy());
        m.unmount();
        QTRY_VERIFY(data->bytesAvailable() >= 8);
        QCOMPARE(data->readAll(), mediaControl(5));
        data->write(mediaControl(6));
        QTRY_VERIFY(!m.busy());
        m.mount(l, false, iso.fileName());
        QTRY_VERIFY(server.hasPendingConnections());
        health = server.nextPendingConnection();
        QTRY_VERIFY(health->bytesAvailable() >= 8);
        health->readAll();
        health->write(mediaControl(9, QByteArray::fromHex("03ff01ff")));
        QTRY_VERIFY(!m.busy());
        QVERIFY(m.status().contains("occupied"));
    }

    void cancelConnection()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Session s;
        s.open(
            {{"host", "127.0.0.1"},
             {"user", "u"},
             {"password", "p"},
             {"autoArm", false},
             {"tls", false},
             {"port", server.serverPort()}});
        QTRY_VERIFY(server.hasPendingConnections());
        s.close();
        QVERIFY(!s.busy());
        QTest::qWait(10);
        QCOMPARE(s.status(), QString("Disconnected"));
    }
};
QTEST_GUILESS_MAIN(CoreTests)
#include "core_tests.moc"
