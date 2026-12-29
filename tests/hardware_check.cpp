#include "core/ocr.h"
#include "ui/mainwindow.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenu>
#include <QRegularExpression>
#include <QSslConfiguration>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <iostream>

namespace {
struct Checks
{
    QJsonObject report{{"version", QATENTION_VERSION}};
    QStringList failures;

    void check(bool passed, const QString& name)
    {
        if (!passed) {
            failures.append(name);
        }
    }

    int finish()
    {
        report["passed"] = failures.isEmpty();
        report["failures"] = QJsonArray::fromStringList(failures);
        std::cout
            << QJsonDocument(report).toJson(QJsonDocument::Compact).constData()
            << '\n';
        return failures.isEmpty() ? 0 : 1;
    }
};

int invalid(const char* message)
{
    std::cerr << message << '\n';
    return 2;
}

bool displayMenus(const MainWindow& window, bool enabled)
{
    QStringList names{
        "Display preference",
        "Frame rate limit",
        "Full-frame requests"};
    for (auto* menu: window.findChildren<QMenu*>()) {
        if (menu->menuAction()->isEnabled() == enabled) {
            names.removeAll(menu->title());
        }
    }
    return names.isEmpty();
}

bool storageProbe(MainWindow& window, aten::Session& session, int timeout)
{
    auto* media = window.findChild<aten::Media*>();
    if (!media || !session.atenControls()) {
        return false;
    }
    session.probeMedia(*media);
    bool mount = false, unmount = false;
    for (auto* action: window.findChildren<QAction*>()) {
        if (action->text() == "Mount ISO…") {
            mount = action->isEnabled();
        }
        if (action->text() == "Unmount ISO") {
            unmount = !action->isEnabled();
        }
    }
    return media->probing() && !media->hasImage() && mount && unmount &&
           QTest::qWaitFor(
               [&] { return !media->busy() || !session.connected(); },
               timeout) &&
           media->status().startsWith("Slot ");
}
}   // namespace

int main(int argc, char** argv)
{
    // No interactive window, saved profiles, host input, power commands or ISO
    // mounts.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    app.setApplicationVersion(QATENTION_VERSION);
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Check one live BMC. Pipe a single JSON line with username and "
        "password on stdin.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOptions(
        {{"host", "BMC hostname or IP address", "host"},
         {"web-port", "HTTPS port", "port", "443"},
         {"ca-file",
          "Additional trusted PEM certificates for this run",
          "file"},
         {"console-sha256",
          "Trusted ATEN console certificate SHA-256 (hex)",
          "digest"},
         {"console-port", "Port bound to the ATEN pin", "port", "5900"},
         {"expect-protocol", "Require aten, supermicro or megarac", "protocol"},
         {"expect-size", "Require the given resolution", "WIDTHxHEIGHT"},
         {"probe-media", "Query ATEN storage slots without attaching media"},
         {"timeout", "Seconds per live check (1-120)", "seconds", "30"},
         {"ocr-language", "OCR language codes, e.g. eng+rus", "codes", "eng"},
         {"ocr", "Include recognized text from the last frame in screenText"},
         {"frame-hashes",
          "Include SHA-256 of first and refreshed ARGB32 frames"}});
    if (!parser.parse(app.arguments())) {
        return invalid("Invalid options. Use --help.");
    }
    if (parser.isSet("help")) {
        parser.showHelp();
    }
    if (parser.isSet("version")) {
        parser.showVersion();
    }
    const auto host = parser.value("host").trimmed();
    QUrl address;
    address.setHost(host);
    const auto protocol = parser.value("expect-protocol");
    const auto size = parser.value("expect-size");
    const auto pin = parser.value("console-sha256").toLower();
    const int port = parser.value("web-port").toInt();
    const int consolePort = parser.value("console-port").toInt();
    const int seconds = parser.value("timeout").toInt();
    if (!parser.positionalArguments().isEmpty() || address.host().isEmpty() ||
        port < 1 || port > 65535 || consolePort < 1 || consolePort > 65535 ||
        seconds < 1 || seconds > 120 ||
        (parser.isSet("expect-protocol") && protocol != "aten" &&
         protocol != "supermicro" && protocol != "megarac") ||
        (parser.isSet("expect-size") &&
         !QRegularExpression("^[1-9][0-9]{0,3}x[1-9][0-9]{0,3}$")
              .match(size)
              .hasMatch()) ||
        (parser.isSet("console-sha256") &&
         !QRegularExpression("^[a-f0-9]{64}$").match(pin).hasMatch()) ||
        (parser.isSet("console-port") && pin.isEmpty()) ||
        (protocol == "supermicro" && !pin.isEmpty()) ||
        (protocol == "megarac" &&
         (!pin.isEmpty() || parser.isSet("probe-media"))))
    {
        return invalid(
            "Missing or invalid hardware check options. Use --help.");
    }
    const int timeout = seconds * 1000;
    if (parser.isSet("ca-file")) {
        QFile file(parser.value("ca-file"));
        if (!file.open(QIODevice::ReadOnly)) {
            return invalid("Cannot open CA file.");
        }
        const auto certs = QSslCertificate::fromDevice(&file);
        if (certs.isEmpty()) {
            return invalid("No PEM certificates found.");
        }
        auto ssl = QSslConfiguration::defaultConfiguration();
        ssl.addCaCertificates(certs);
        QSslConfiguration::setDefaultConfiguration(ssl);
    }
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) {
        return invalid("Cannot read credentials.");
    }
    const auto auth = QJsonDocument::fromJson(input.readLine(65536)).object();
    if (auth["username"].toString().isEmpty() ||
        auth["password"].toString().isEmpty())
    {
        return invalid("Pipe one JSON line containing username and password.");
    }
    QVariantMap options{
        {"host", host},
        {"user", auth["username"].toString()},
        {"password", auth["password"].toString()},
        {"webPort", port},
        {"allowUntrusted", false},
        {"autoReconnect", false}};
    if (!pin.isEmpty()) {
        options["consoleTrust"] =
            QVariantMap{{"host", host}, {"port", consolePort}, {"sha256", pin}};
    }
    QTemporaryDir work;
    if (!work.isValid()) {
        return invalid("Cannot create private trace directory.");
    }
    Checks checks;
    checks.report["host"] = host;
    int frames = 0, logoutStatus = 0;
    bool loggedOut = false;
    QImage first, latest;
    aten::Profiles profiles(work.filePath("profiles.json"));
    aten::DebugLog log(work.filePath("log"));
    MainWindow window(&profiles, &log, true);
    window.show();
    auto* console = window.findChild<Console*>();
    if (!console || !console->session()) {
        return invalid("Missing desktop console.");
    }
    auto& session = *console->session();
    QObject::connect(
        &session,
        &aten::Session::frameReady,
        &window,
        [&](const QImage& image)
        {
            if (!frames++) {
                first = image;
            }
            latest = image;
        });
    QObject::connect(
        &session,
        &aten::Session::logoutResult,
        &window,
        [&](int status, bool ok)
        {
            logoutStatus = status;
            loggedOut = ok;
        });
    const auto trace = work.filePath("video.jsonl");
    if (!session.startVideoTrace(trace)) {
        return invalid("Cannot start video trace.");
    }
    session.open(options);
    checks.check(
        QTest::qWaitFor([&] { return frames || !session.busy(); }, timeout),
        "first-frame-timeout");
    checks.check(session.connected(), "connection");
    checks.check(!first.isNull(), "first-frame");
    if (session.connected() && frames) {
        const bool aten = session.atenControls();
        const QString actual = session.supermicroConsole() ? "supermicro"
                               : !aten                     ? "megarac"
                                                           : "aten";
        checks.report["protocol"] = actual;
        checks.check(protocol.isEmpty() || protocol == actual, "protocol");
        checks.check(!aten || session.mediaEndpoint().tls, "console-tls");
        checks.check(displayMenus(window, aten), "display-controls");
        const int before = frames;
        session.refresh();
        checks.check(
            QTest::qWaitFor(
                [&] { return frames > before || !session.connected(); },
                timeout) &&
                frames > before,
            "refresh");
        const auto resolution =
            QString("%1x%2").arg(latest.width()).arg(latest.height());
        checks.report["resolution"] = resolution;
        checks.check(
            (size.isEmpty() || size == resolution) &&
                console->remoteFrameSize() == latest.size(),
            "resolution");
        if (parser.isSet("frame-hashes")) {
            checks.report["firstSha256"] =
                QString::fromLatin1(aten::imageHash(first));
            checks.report["refreshedSha256"] =
                QString::fromLatin1(aten::imageHash(latest));
        }
        if (parser.isSet("probe-media")) {
            const bool ok = storageProbe(window, session, timeout);
            checks.report["mediaProbe"] = ok;
            checks.check(ok, "media-probe");
        }
        checks.check(session.connected(), "session-dropped");
    }
    session.stopVideoTrace();
    checks.report["frames"] = frames;
    checks.check(
        window.close() && !session.busy() && !session.logoutPending() &&
            session.users().isEmpty(),
        "shutdown");
    checks.report["logoutHttp"] = logoutStatus;
    checks.check(loggedOut, "logout");
    if (frames) {
        try {
            const auto stats = aten::verifyVideoTrace(trace);
            checks.report["packets"] = stats.packets;
            checks.report["mismatches"] = stats.mismatches;
            checks.check(
                stats.compared == stats.packets && stats.packets >= frames &&
                    !stats.mismatches &&
                    stats.finalHash == aten::imageHash(latest),
                "replay");
        } catch (const std::exception&) {
            checks.check(false, "replay");
        }
    }
    if (parser.isSet("ocr")) {
        const auto result =
            aten::recognizeScreen(latest, parser.value("ocr-language"));
        if (result.error.isEmpty()) {
            checks.report["screenText"] = result.text;
        } else {
            checks.report["ocrError"] = result.error;
            checks.check(false, "ocr");
        }
    }
    return checks.finish();
}
