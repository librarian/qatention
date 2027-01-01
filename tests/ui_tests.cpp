#include "core/ocr.h"
#include "mockconsole.h"
#include "ui/clientselector.h"
#include "ui/launchoptions.h"
#include "ui/mainwindow.h"

#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

class UiTests: public QObject
{
    Q_OBJECT
private slots:

    void profileClientSelector()
    {
        aten::Session session;
        ClientSelector selector(nullptr);
        auto* mode = selector.findChild<QComboBox*>("clientMode");
        auto* details = selector.findChild<QLabel*>("clientDetails");
        auto* password = selector.findChild<QLineEdit*>("clientPassphrase");
        QVERIFY(mode && details && password);
        QCOMPARE(selector.selection().value("clientMode").toString(), "auto");
        mode->setCurrentIndex(mode->findData("legacy"));
        QVERIFY(details->text().contains("2026-05-17"));
        QCOMPARE(selector.selection().value("clientMode").toString(), "legacy");
        selector.load(
            {{"clientMode", "custom"},
             {"clientFile", ":/resources/client-cert.pem"},
             {"clientKeyFile", ":/resources/client-key.pem"}});
        auto options = selector.selection();
        QVERIFY(!options.value("clientIdentity")
                     .value<aten::ClientIdentity>()
                     .certificate.isNull());
        QCOMPARE(password->echoMode(), QLineEdit::Password);
        password->setText("do not reuse");
        selector.load({{"clientMode", "current"}});
        QVERIFY(password->text().isEmpty());
        QVERIFY(!selector.selection().contains("clientFile"));
        QVERIFY(details->text().contains("2041-05-24"));
        selector.load({{"clientMode", "custom"}});
        QVERIFY_EXCEPTION_THROWN(selector.selection(), aten::Error);
    }

    void protectedClientArchive()
    {
        const auto openssl = QStandardPaths::findExecutable("openssl");
        if (openssl.isEmpty() || QSslSocket::activeBackend() != "openssl") {
            QSKIP("Generating a protected P12 fixture requires OpenSSL");
        }
        aten::Session session;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto pem = dir.filePath("identity.pem");
        const auto p12 = dir.filePath("identity.p12");
        const auto identity =
            aten::loadClientIdentity({{"clientMode", "current"}});
        QFile file(pem);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(identity.certificate.toPem());
        file.write(identity.key.toPem());
        file.close();
        ClientSelector selector(nullptr);
        selector.load({{"clientMode", "custom"}, {"clientFile", pem}});
        const auto combined = selector.selection()
                                  .value("clientIdentity")
                                  .value<aten::ClientIdentity>();
        QVERIFY(combined.key == identity.key);
        QCOMPARE(
            QProcess::execute(
                openssl,
                {"pkcs12",
                 "-export",
                 "-in",
                 pem,
                 "-inkey",
                 pem,
                 "-out",
                 p12,
                 "-passout",
                 "pass:fixture"}),
            0);
        selector.load({{"clientMode", "custom"}, {"clientFile", p12}});
        auto* passphrase = selector.findChild<QLineEdit*>("clientPassphrase");
        QVERIFY(passphrase);
        passphrase->setText("incorrect");
        QVERIFY_EXCEPTION_THROWN(selector.selection(), aten::Error);
        passphrase->setText("fixture");
        const auto selected = selector.selection()
                                  .value("clientIdentity")
                                  .value<aten::ClientIdentity>();
        QCOMPARE(selected.certificate, identity.certificate);
        QVERIFY(selected.key == identity.key);
        QVERIFY(!selected.allowLegacyRetry);
    }

    void restoredTabsStayDisconnected()
    {
        QTemporaryDir dir;
        const auto format = QSettings::defaultFormat();
        const auto organization = QCoreApplication::organizationName(),
                   application = QCoreApplication::applicationName();

        struct Restore
        {
            QSettings::Format format;
            QString organization, application;

            ~Restore()
            {
                QSettings::setDefaultFormat(format);
                QCoreApplication::setOrganizationName(organization);
                QCoreApplication::setApplicationName(application);
            }
        } restore{format, organization, application};

        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(
            QSettings::IniFormat,
            QSettings::UserScope,
            dir.path());
        QCoreApplication::setOrganizationName("qatention-tests");
        QCoreApplication::setApplicationName("startup");
        QSettings settings;
        settings.setValue("reopenTabs", true);
        settings.setValue("openTabs", QStringList{"Saved BMC"});
        settings.sync();
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        QVERIFY(profiles.save(
            "Saved BMC",
            {{"host", "127.0.0.1"},
             {"webPort", server.serverPort()},
             {"user", "admin"},
             {"password", "test"},
             {"autoArm", true}}));
        MainWindow window(&profiles, &log, false);
        window.show();
        auto* tabs = window.findChild<QTabWidget*>();
        QCOMPARE(tabs->count(), 1);
        QVERIFY(tabs->tabText(0).contains("Saved BMC"));
        QTest::qWait(150);
        QVERIFY(!server.hasPendingConnections());
        auto* session = window.findChild<aten::Session*>();
        QVERIFY(session);
        QVERIFY(!session->busy());
        QVERIFY(
            !window.findChild<QMessageBox*>("consoleCertificateTrustDialog"));
        tabs->insertTab(0, new QWidget, "New session");
        tabs->setCurrentIndex(1);
        QVERIFY(window.close());
        QCOMPARE(
            settings.value("openTabs").toStringList(),
            QStringList{"Saved BMC"});
        QCOMPARE(settings.value("activeTab", -1).toInt(), 0);
    }

    void closeWaitsForWebLogout()
    {
        QTemporaryDir dir;
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();
        QTcpServer web;
        QVERIFY(web.listen(QHostAddress::LocalHost));
        bool authenticated = false, loggedOut = false;
        connect(
            &web,
            &QTcpServer::newConnection,
            &web,
            [&]
            {
                auto* socket = web.nextPendingConnection();
                connect(
                    socket,
                    &QTcpSocket::readyRead,
                    socket,
                    [&, socket]
                    {
                        const auto data =
                            socket->peek(socket->bytesAvailable());
                        if (!data.contains("\r\n\r\n")) {
                            return;
                        }
                        if (data.startsWith("POST /cgi/login.cgi")) {
                            if (!data.contains("pwd=fixture")) {
                                return;
                            }
                            socket->readAll();
                            socket->write(
                                "HTTP/1.1 200 OK\r\nSet-Cookie: SID=test; "
                                "Path=/\r\nContent-Length: 0\r\nConnection: "
                                "close\r\n\r\n");
                            socket->disconnectFromHost();
                        } else if (data.startsWith("GET /cgi/url_redirect")) {
                            authenticated = true;
                        } else if (data.startsWith("GET /cgi/logout.cgi")) {
                            socket->readAll();
                            QTimer::singleShot(
                                50,
                                socket,
                                [&, socket]
                                {
                                    loggedOut = true;
                                    socket->write(
                                        "HTTP/1.1 200 OK\r\nContent-Length: "
                                        "0\r\nConnection: close\r\n\r\n");
                                    socket->disconnectFromHost();
                                });
                        }
                    });
            });
        auto* session = window.findChild<aten::Session*>();
        QVERIFY(session);
        session->open(
            {{"host", "127.0.0.1"},
             {"http", true},
             {"webPort", web.serverPort()},
             {"user", "fixture"},
             {"password", "fixture"}});
        QTRY_VERIFY(authenticated);
        QVERIFY(window.close());
        QVERIFY(loggedOut);
        QVERIFY(!session->logoutPending());
    }

    void consoleTrustDialogCancel()
    {
        QTemporaryDir dir;
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();
        auto* session = window.findChild<aten::Session*>();
        QVERIFY(session);
        QFile f(":/resources/client-cert.pem");
        QVERIFY(f.open(QIODevice::ReadOnly));
        session->consoleCertificateUntrusted(
            "bmc.example",
            5900,
            QSslCertificate(f.readAll()));
        auto* dialog =
            window.findChild<QMessageBox*>("consoleCertificateTrustDialog");
        QVERIFY(dialog);
        QCOMPARE(dialog->defaultButton(), dialog->button(QMessageBox::Cancel));
        QVERIFY(dialog->text().contains("bmc.example:5900"));
        dialog->button(QMessageBox::Cancel)->click();
        QVERIFY(profiles.entries().isEmpty());
        QVERIFY(!session->busy());
    }

    void consoleStartup_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("server-default") << 0;
        QTest::newRow("explicit-444") << 444;
    }

    void wordSelection()
    {
        aten::ScreenText result;
        result.words = {{{}, "Boot", 1}, {{}, "menu", 1}, {{}, "Enter", 2}};
        QCOMPARE(result.selection(0, 1), "Boot menu");
        QCOMPARE(result.selection(2, 0), "Boot menu\nEnter");
        QVERIFY(result.selection(-1, 0).isEmpty());
    }

    void copyScreenText()
    {
        if (QStandardPaths::findExecutable(
                "tesseract",
                {QCoreApplication::applicationDirPath()})
                .isEmpty() &&
            QStandardPaths::findExecutable("tesseract").isEmpty())
        {
            QSKIP("Optional Tesseract executable unavailable");
        }
        QTemporaryDir dir;
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();
        auto* console = window.findChild<Console*>();
        QVERIFY(console);
        MockConsole server;
        server.connectSession(*console->session(), 0);
        QImage frame(640, 120, QImage::Format_RGB32);
        frame.fill(Qt::black);
        QPainter painter(&frame);
        painter.setPen(Qt::white);
        QFont font;
        font.setPixelSize(22);
        painter.setFont(font);
        painter.drawText(20, 50, "System ready");
        painter.end();
        console->session()->frameReady(frame);
        QAction* action = nullptr;
        for (auto* item: window.findChildren<QAction*>()) {
            if (item->text() == "Copy screen text…") {
                action = item;
            }
        }
        QVERIFY(action && action->isEnabled());
        QApplication::clipboard()->setText("unchanged");
        QTimer::singleShot(
            0,
            &window,
            [&]
            {
                auto* dialog =
                    qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                QTimer::singleShot(8000, dialog, &QDialog::reject);
                console->session()->clearFrame();
                auto* text = dialog->findChild<QPlainTextEdit*>();
                QVERIFY(text);
                QTRY_COMPARE(text->toPlainText(), "System ready");
                QCOMPARE(QApplication::clipboard()->text(), "unchanged");
                for (auto* button: dialog->findChildren<QPushButton*>()) {
                    if (button->text() == "Copy all") {
                        button->click();
                        return;
                    }
                }
                QFAIL("Missing copy button");
            });
        action->trigger();
        QCOMPARE(QApplication::clipboard()->text(), "System ready");

        // Select directly on the snapshot after a resize and a live frame
        // change.
        console->session()->frameReady(frame);
        QAction* select = nullptr;
        for (auto* item: window.findChildren<QAction*>()) {
            if (item->text() == "Select text on screen") {
                select = item;
            }
        }
        QVERIFY(select && select->isEnabled());
        select->trigger();
        auto* overlay = window.findChild<QWidget*>("textOverlay");
        QVERIFY(overlay && overlay->isVisible());
        QVERIFY(!console->isEnabled());
        console->session()->clearFrame();
        window.resize(900, 600);
        auto* status = overlay->findChild<QLabel*>();
        QVERIFY(status);
        QTRY_VERIFY(status->text().startsWith("Frozen frame"));
        auto point = [&](int x)
        {
            const auto scale = qreal(overlay->width()) / frame.width();
            const auto center = status->parentWidget()->y() / 2;
            return QPoint(qRound(x * scale), center - qRound(17 * scale));
        };
        QTest::mouseClick(overlay, Qt::LeftButton, Qt::NoModifier, point(35));
        QTest::keySequence(overlay, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), "System");
        QTest::keySequence(overlay, QKeySequence::SelectAll);
        QTest::keySequence(overlay, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), "System ready");
        QApplication::clipboard()->clear();
        QTest::mousePress(overlay, Qt::LeftButton, Qt::NoModifier, point(35));
        QTest::mouseMove(overlay, point(120));
        QTest::mouseRelease(
            overlay,
            Qt::LeftButton,
            Qt::NoModifier,
            point(120));
        QTest::keySequence(overlay, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), "System ready");
        QTest::keyClick(overlay, Qt::Key_Escape);
        QVERIFY(console->isEnabled());
        QTest::keyClick(console, Qt::Key_F11);
        server.compareInput(
            aten::keyEvent(0x44, true) + aten::keyEvent(0x44, false));
    }

    void consoleStartup()
    {
        QFETCH(int, mode);
        QTemporaryDir dir;
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();
        auto* console = window.findChild<Console*>();
        QVERIFY(console);
        console->session()->setDisplay(11, mode);
        MockConsole server;
        server.connectSession(*console->session(), mode);
        QVERIFY(console->session()->connected());
        console->setFocus();
        QTRY_VERIFY(console->hasFocus());

        // Exercise the real QAction and use F11 as a wire marker. Any
        // fullscreen modifier packets would precede the F11 press.
        QTest::keyClick(
            console,
            Qt::Key_Return,
            Qt::ControlModifier | Qt::AltModifier);
        QTRY_VERIFY(window.isFullScreen());
        QTest::keyClick(
            console,
            Qt::Key_Return,
            Qt::ControlModifier | Qt::AltModifier);
        QTRY_VERIFY(!window.isFullScreen());
        QTest::keyClick(console, Qt::Key_F11);
        server.compareInput(
            aten::keyEvent(0x44, true) + aten::keyEvent(0x44, false));
    }

    void probingDoesNotActLikeMountedMedia()
    {
        QTemporaryDir dir;
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();
        auto* session = window.findChild<aten::Session*>();
        auto* media = window.findChild<aten::Media*>();
        QVERIFY(session && media);
        MockConsole console;
        session->setDisplay(11, 0);
        console.connectSession(*session);
        QTcpServer listener;
        QVERIFY(listener.listen(QHostAddress::LocalHost));
        auto endpoint = session->mediaEndpoint();
        endpoint.mediaPort = listener.serverPort();
        QAction *mount = nullptr, *unmount = nullptr;
        for (auto* action: window.findChildren<QAction*>()) {
            if (action->text() == "Mount ISO…") {
                mount = action;
            }
            if (action->text() == "Unmount ISO") {
                unmount = action;
            }
        }
        if (!mount || !unmount) {
            QFAIL("Missing ISO actions");
        }
        media->probe(endpoint, false);
        QVERIFY(media->probing());
        QVERIFY(mount->isEnabled());
        QVERIFY(!unmount->isEnabled());

        QFile iso(dir.filePath("test.iso"));
        QVERIFY(iso.open(QIODevice::WriteOnly));
        QVERIFY(iso.resize(2048));
        iso.close();
        media->mount(endpoint, false, iso.fileName());
        QVERIFY(!media->probing());
        QVERIFY(media->hasImage());
        QCOMPARE(media->path(), iso.fileName());
        QVERIFY(!mount->isEnabled());
        QVERIFY(unmount->isEnabled());
        media->unmount();
        media->probe(endpoint, false);
        QVERIFY(media->probing());
        QTimer::singleShot(
            0,
            &window,
            []
            {
                if (auto* box = qobject_cast<QMessageBox*>(
                        QApplication::activeModalWidget()))
                {
                    box->done(QMessageBox::No);
                }
            });
        QVERIFY(window.close());
        QVERIFY(!media->busy());
    }

    void menusTabsAndView()
    {
        QTemporaryDir dir;
        aten::Profiles profiles(dir.filePath("profiles.json"));
        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();
        auto* tabs = window.findChild<QTabWidget*>();
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 1);
        QAction* logging = nullptr;
        for (auto* action: window.findChildren<QAction*>()) {
            if (action->text() == "Enable debug logging") {
                logging = action;
            }
        }
        if (!logging) {
            QFAIL("Missing debug logging action");
        }
        log.setEnabled(true);
        QVERIFY(logging->isChecked());
        logging->trigger();
        QVERIFY(!log.enabled());
        const auto menus = window.menuBar()->actions();
        QCOMPARE(menus.size(), 8);
        QStringList expected = {
            "&Power",
            "&Keys",
            "&Mouse",
            "&View",
            "&Connection",
            "&Logging",
            "&Storage",
            "&Help"};
        for (int i = 0; i < expected.size(); ++i) {
            QCOMPARE(menus[i]->text(), expected[i]);
        }
        auto* plus = tabs->findChild<QToolButton*>("newSessionButton");
        QVERIFY(plus);
        // New-tab opens a modal connection dialog; cancel it without network
        // access.
        QTimer dismiss;
        dismiss.setInterval(30);
        bool dialogSeen = false;
        connect(
            &dismiss,
            &QTimer::timeout,
            &window,
            [&]
            {
                if (auto* dialog = qobject_cast<QDialog*>(
                        QApplication::activeModalWidget()))
                {
                    dialogSeen = true;
                    dialog->reject();
                    dismiss.stop();
                }
            });
        dismiss.start();
        QVERIFY(
            QMetaObject::invokeMethod(
                tabs,
                "tabBarDoubleClicked",
                Q_ARG(int, 0)));
        QVERIFY(dialogSeen);
        QCOMPARE(tabs->count(), 1);   // Configure the existing empty tab.
        dismiss.start();
        plus->click();
        QCOMPARE(tabs->count(), 2);
        QVERIFY(tabs->tabText(0).endsWith("[1]"));
        QVERIFY(tabs->tabText(1).endsWith("[2]"));
        tabs->setCurrentIndex(0);
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(
            QMetaObject::invokeMethod(
                tabs,
                "tabCloseRequested",
                Q_ARG(int, 1)));
        QCOMPARE(tabs->count(), 1);
        QAction *serverDefault = nullptr, *normal = nullptr, *quality = nullptr;
        bool found = false;
        for (auto* a: window.findChildren<QAction*>()) {
            if (a->text() == "Server default") {
                serverDefault = a;
            } else if (a->text() == "Normal (4:2:2)") {
                normal = a;
            } else if (a->text() == "Quality") {
                quality = a;
            }
            if (a->text() == "Full screen") {
                QCOMPARE(
                    a->shortcut(),
                    QKeySequence(Console::fullScreenShortcut));
                a->trigger();
                QVERIFY(window.isFullScreen());
                a->trigger();
                QVERIFY(!window.isFullScreen());
                found = true;
            }
        }
        QVERIFY(found);
        QVERIFY(serverDefault && normal && quality);
        serverDefault->trigger();
        QVERIFY(!quality->isEnabled());
        normal->trigger();
        QVERIFY(quality->isEnabled());
        for (auto c: QString("aA1!\\|~\n")) {
            bool shift = false;
            QVERIFY(Console::characterUsage(c, shift) != 0);
        }
        bool shift = false;
        QCOMPARE(Console::characterUsage(QChar(0x20ac), shift), quint32(0));
        window.close();
    }

    void launchOptionsParsing()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        aten::Profiles profiles(dir.filePath("profiles.json"));
        QVERIFY(profiles.save(
            "Lab",
            {{"host", "lab.example"},
             {"user", "labuser"},
             {"password", "labpass"},
             {"autoArm", false},
             {"port", 5905},
             {"tls", true},
             {"clientMode", "custom"},
             {"clientFile", "/tmp/lab.pfx"}}));

        const QProcessEnvironment emptyEnv;
        auto plain = parseLaunchOptions({"qatention"}, emptyEnv, profiles);
        QVERIFY(plain.error.isEmpty());
        QVERIFY(!plain.hasOverrides);
        QVERIFY(!plain.connect);
        QVERIFY(!plain.smokeTest);

        auto help =
            parseLaunchOptions({"qatention", "--help"}, emptyEnv, profiles);
        QVERIFY(help.exitRequested);
        QCOMPARE(help.exitCode, 0);
        QVERIFY(help.message.contains("--profile"));
        QVERIFY(help.message.contains("--password-stdin"));

        auto version =
            parseLaunchOptions({"qatention", "--version"}, emptyEnv, profiles);
        QVERIFY(version.exitRequested);
        QCOMPARE(version.exitCode, 0);

        QProcessEnvironment badEnv;
        badEnv.insert("QATENTION_PORT", "not-a-port");
        auto smoke = parseLaunchOptions(
            {"qatention", "--smoke-test"},
            badEnv,
            profiles);
        QVERIFY(smoke.error.isEmpty());
        QVERIFY(smoke.smokeTest);

        QVERIFY(!parseLaunchOptions({"qatention", "--bogus"}, emptyEnv, profiles)
                     .error.isEmpty());
        QVERIFY(!parseLaunchOptions({"qatention", "extra"}, emptyEnv, profiles)
                     .error.isEmpty());
        QVERIFY(!parseLaunchOptions(
                     {"qatention", "--profile", "missing"},
                     emptyEnv,
                     profiles)
                     .error.isEmpty());

        // Profile <- Env <- CLI precedence.
        QProcessEnvironment env;
        env.insert("QATENTION_PROFILE", "Lab");
        env.insert("QATENTION_HOST", "env.example");
        env.insert("QATENTION_PORT", "5910");
        env.insert("QATENTION_CONNECT", "yes");
        auto fromEnv = parseLaunchOptions({"qatention"}, env, profiles);
        QVERIFY(fromEnv.error.isEmpty());
        QVERIFY(fromEnv.hasOverrides);
        QVERIFY(fromEnv.connect);
        QVERIFY(fromEnv.warnings.isEmpty());
        QCOMPARE(fromEnv.profileName, "Lab");
        QCOMPARE(fromEnv.options.value("host").toString(), "env.example");
        QCOMPARE(fromEnv.options.value("user").toString(), "labuser");
        QCOMPARE(fromEnv.options.value("password").toString(), "labpass");
        QCOMPARE(fromEnv.options.value("port").toInt(), 5910);
        QCOMPARE(fromEnv.options.value("clientMode").toString(), "custom");
        QCOMPARE(fromEnv.options.value("clientFile").toString(), "/tmp/lab.pfx");

        // CLI overrides env and profile; switching client mode clears file.
        auto fromCli = parseLaunchOptions(
            {"qatention",
             "--host",
             "cli.example",
             "--user",
             "cliuser",
             "--password",
             "clipass",
             "--port",
             "1234",
             "--no-tls",
             "--verify-cert",
             "--client-mode",
             "current"},
            env,
            profiles);
        QVERIFY(fromCli.error.isEmpty());
        QVERIFY(fromCli.warnings.isEmpty());
        QCOMPARE(fromCli.options.value("host").toString(), "cli.example");
        QCOMPARE(fromCli.options.value("user").toString(), "cliuser");
        QCOMPARE(fromCli.options.value("password").toString(), "clipass");
        QCOMPARE(fromCli.options.value("port").toInt(), 1234);
        QCOMPARE(fromCli.options.value("tls").toBool(), false);
        QCOMPARE(fromCli.options.value("allowUntrusted").toBool(), false);
        QCOMPARE(fromCli.options.value("clientMode").toString(), "current");
        QVERIFY(!fromCli.options.contains("clientFile"));

        // --http defaults webPort to 80 when unset.
        auto httpDefault = parseLaunchOptions(
            {"qatention", "--host", "bmc.example", "--http"},
            emptyEnv,
            profiles);
        QVERIFY(httpDefault.error.isEmpty());
        QCOMPARE(httpDefault.options.value("http").toBool(), true);
        QCOMPARE(httpDefault.options.value("webPort").toInt(), 80);

        // --client-pfx implies custom mode; conflict with non-custom fails.
        auto pfx = parseLaunchOptions(
            {"qatention",
             "--host",
             "bmc.example",
             "--client-pfx",
             "/tmp/c.pfx",
             "--client-key",
             "/tmp/c.key"},
            emptyEnv,
            profiles);
        QVERIFY(pfx.error.isEmpty());
        QCOMPARE(pfx.options.value("clientMode").toString(), "custom");
        QCOMPARE(pfx.options.value("clientFile").toString(), "/tmp/c.pfx");
        QCOMPARE(pfx.options.value("clientKeyFile").toString(), "/tmp/c.key");
        QVERIFY(!parseLaunchOptions(
                     {"qatention",
                      "--client-mode",
                      "current",
                      "--client-pfx",
                      "/tmp/c.pfx"},
                     emptyEnv,
                     profiles)
                     .error.isEmpty());

        // Stdin password: LF with spaces, CRLF multi-line, EOF without newline.
        auto parseStdin = [&](const QByteArray& data,
                              const QProcessEnvironment& e = {})
        {
            QBuffer buf;
            buf.setData(data);
            buf.open(QIODevice::ReadOnly);
            return parseLaunchOptions(
                {"qatention",
                 "--host",
                 "bmc.example",
                 "--user",
                 "admin",
                 "--password-stdin"},
                e,
                profiles,
                &buf);
        };
        QProcessEnvironment pwEnv;
        pwEnv.insert("QATENTION_PASSWORD", "from-env");
        auto lf = parseStdin("  secret pass \n", pwEnv);
        QVERIFY(lf.error.isEmpty());
        QCOMPARE(lf.options.value("password").toString(), "  secret pass ");
        auto crlf = parseStdin("winpass\r\nsecond-line\n");
        QVERIFY(crlf.error.isEmpty());
        QCOMPARE(crlf.options.value("password").toString(), "winpass");
        auto eof = parseStdin("bare");
        QVERIFY(eof.error.isEmpty());
        QCOMPARE(eof.options.value("password").toString(), "bare");
        QVERIFY(!parseStdin("").error.isEmpty());
        QVERIFY(!parseStdin("\r\n").error.isEmpty());
        QVERIFY(!parseStdin(QByteArray(5000, 'a')).error.isEmpty());

        // Conflicts, invalid values, and mode-mismatch warnings.
        QVERIFY(!parseLaunchOptions(
                     {"qatention", "--password", "a", "--password-stdin"},
                     emptyEnv,
                     profiles)
                     .error.isEmpty());
        QVERIFY(!parseLaunchOptions(
                     {"qatention", "--web-login", "--direct"},
                     emptyEnv,
                     profiles)
                     .error.isEmpty());
        QVERIFY(!parseLaunchOptions(
                     {"qatention", "--port", "0"},
                     emptyEnv,
                     profiles)
                     .error.isEmpty());
        QVERIFY(!parseLaunchOptions(
                     {"qatention", "--port", "65536"},
                     emptyEnv,
                     profiles)
                     .error.isEmpty());
        QProcessEnvironment badBool;
        badBool.insert("QATENTION_CONNECT", "maybe");
        QVERIFY(!parseLaunchOptions({"qatention"}, badBool, profiles)
                     .error.isEmpty());
        QProcessEnvironment connectFalse;
        connectFalse.insert("QATENTION_CONNECT", "0");
        auto noConnect =
            parseLaunchOptions({"qatention"}, connectFalse, profiles);
        QVERIFY(noConnect.error.isEmpty());
        QVERIFY(!noConnect.hasOverrides);

        auto warnPort = parseLaunchOptions(
            {"qatention", "--host", "bmc.example", "--port", "1234"},
            emptyEnv,
            profiles);
        QVERIFY(warnPort.error.isEmpty());
        QCOMPARE(warnPort.warnings.size(), 1);
        auto warnWeb = parseLaunchOptions(
            {"qatention",
             "--host",
             "bmc.example",
             "--direct",
             "--web-port",
             "8443"},
            emptyEnv,
            profiles);
        QVERIFY(warnWeb.error.isEmpty());
        QCOMPARE(warnWeb.warnings.size(), 1);

        // Full env var coverage for booleans and names.
        QProcessEnvironment fullEnv;
        fullEnv.insert("QATENTION_NAME", "Custom Tab");
        fullEnv.insert("QATENTION_HOST", "h.example");
        fullEnv.insert("QATENTION_USER", "u");
        fullEnv.insert("QATENTION_PASSWORD", "p");
        fullEnv.insert("QATENTION_WEB_PORT", "8443");
        fullEnv.insert("QATENTION_WEB_LOGIN", "true");
        fullEnv.insert("QATENTION_HTTP", "1");
        fullEnv.insert("QATENTION_VERIFY_CERT", "on");
        fullEnv.insert("QATENTION_SWITCH_JAVA", "yes");
        fullEnv.insert("QATENTION_CONNECT", "1");
        auto full = parseLaunchOptions({"qatention"}, fullEnv, profiles);
        QVERIFY(full.error.isEmpty());
        QVERIFY(full.warnings.isEmpty());
        QCOMPARE(full.options.value("name").toString(), "Custom Tab");
        QCOMPARE(full.options.value("webPort").toInt(), 8443);
        QCOMPARE(full.options.value("autoArm").toBool(), true);
        QCOMPARE(full.options.value("http").toBool(), true);
        QCOMPARE(full.options.value("allowUntrusted").toBool(), false);
        QCOMPARE(full.options.value("switchJava").toBool(), true);
        QVERIFY(full.connect);
    }

    void launchPrefillAndAutoConnect()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString profilesPath = dir.filePath("profiles.json");
        aten::Profiles profiles(profilesPath);
        QVERIFY(profiles.save(
            "Lab",
            {{"host", "lab.example"},
             {"user", "labuser"},
             {"password", "labpass"},
             {"autoArm", true},
             {"webPort", 8443}}));
        QFile beforeFile(profilesPath);
        QVERIFY(beforeFile.open(QIODevice::ReadOnly));
        const QByteArray profilesBefore = beforeFile.readAll();
        beforeFile.close();

        aten::DebugLog log(dir.filePath("log"));
        MainWindow window(&profiles, &log, true);
        window.show();

        // Helper to read form fields inside the modal connection dialog.
        auto dialogValues = [](QDialog* dialog)
        {
            QVariantMap values;
            for (auto* form: dialog->findChildren<QFormLayout*>()) {
                for (int i = 0; i < form->rowCount(); ++i) {
                    auto* labelItem =
                        form->itemAt(i, QFormLayout::LabelRole);
                    auto* fieldItem =
                        form->itemAt(i, QFormLayout::FieldRole);
                    if (!labelItem || !fieldItem) {
                        continue;
                    }
                    auto* label = qobject_cast<QLabel*>(labelItem->widget());
                    if (!label) {
                        continue;
                    }
                    if (auto* edit =
                            qobject_cast<QLineEdit*>(fieldItem->widget()))
                    {
                        values[label->text()] = edit->text();
                    } else if (auto* spin = qobject_cast<QSpinBox*>(
                                   fieldItem->widget()))
                    {
                        values[label->text()] = spin->value();
                    } else if (label->text() == "Saved profile") {
                        if (auto* combo = fieldItem->widget()
                                              ->findChild<QComboBox*>())
                        {
                            values["picker"] = combo->currentText();
                        }
                    }
                }
            }
            return values;
        };

        // Pre-fill without connecting.
        QVariantMap captured;
        QTimer::singleShot(
            0,
            &window,
            [&]
            {
                auto* dialog =
                    qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                captured = dialogValues(dialog);
                dialog->reject();
            });
        auto parsed = parseLaunchOptions(
            {"qatention", "--profile", "Lab", "--host", "override.example"},
            {},
            profiles);
        QVERIFY(parsed.error.isEmpty());
        window.applyLaunch(parsed.options, parsed.profileName, false);
        QCOMPARE(captured.value("picker").toString(), "Lab");
        QCOMPARE(captured.value("Name").toString(), "Lab");
        QCOMPARE(captured.value("Host").toString(), "override.example");
        QCOMPARE(captured.value("Username / token").toString(), "labuser");
        QCOMPARE(captured.value("Password / token").toString(), "labpass");
        QCOMPARE(captured.value("HTTPS port").toInt(), 8443);

        // --connect with missing password keeps dialog open with notice.
        QString noticeText;
        captured.clear();
        QTimer::singleShot(
            0,
            &window,
            [&]
            {
                auto* dialog =
                    qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                if (auto* notice =
                        dialog->findChild<QLabel*>("connectionNotice"))
                {
                    noticeText = notice->text();
                }
                captured = dialogValues(dialog);
                dialog->reject();
            });
        window.applyLaunch(
            {{"host", "new.example"}, {"user", "admin"}},
            {},
            true);
        QVERIFY(noticeText.contains("Missing credentials"));
        QCOMPARE(captured.value("Host").toString(), "new.example");
        QCOMPARE(captured.value("Username / token").toString(), "admin");
        auto* tabs = window.findChild<QTabWidget*>();
        QCOMPARE(tabs->count(), 2);   // Preserved the previous "Lab" tab.

        // --connect against a failing server keeps the window open and values
        // filled in, showing the error.
        QTcpServer failing;
        QVERIFY(failing.listen(QHostAddress::LocalHost));
        bool sawRequest = false;
        connect(
            &failing,
            &QTcpServer::newConnection,
            &failing,
            [&]
            {
                auto* socket = failing.nextPendingConnection();
                connect(
                    socket,
                    &QTcpSocket::readyRead,
                    socket,
                    [&, socket]
                    {
                        sawRequest = true;
                        socket->readAll();
                        socket->write(
                            "HTTP/1.1 401 Unauthorized\r\n"
                            "Content-Length: 0\r\n"
                            "Connection: close\r\n\r\n");
                        socket->disconnectFromHost();
                    });
            });
        window.applyLaunch(
            {{"host", "127.0.0.1"},
             {"http", true},
             {"webPort", failing.serverPort()},
             {"user", "admin"},
             {"password", "wrongpw"}},
            {},
            true);
        QTRY_VERIFY(sawRequest);
        auto* activeSession = qobject_cast<Console*>(
                                  qobject_cast<QScrollArea*>(
                                      tabs->currentWidget())
                                      ->widget())
                                  ->session();
        QVERIFY(activeSession);
        QTRY_VERIFY(!activeSession->busy());
        QVERIFY(window.isVisible());
        QVERIFY(activeSession->status() != "Disconnected");
        QVERIFY(
            window.statusBar()->currentMessage().contains(
                activeSession->status()));

        captured.clear();
        QTimer::singleShot(
            0,
            &window,
            [&]
            {
                auto* dialog =
                    qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                captured = dialogValues(dialog);
                dialog->reject();
            });
        window.connectionDialog();
        QCOMPARE(captured.value("Host").toString(), "127.0.0.1");
        QCOMPARE(captured.value("Username / token").toString(), "admin");
        QCOMPARE(captured.value("Password / token").toString(), "wrongpw");

        // Reusing a tab matching profileName avoids duplicating it.
        QTimer::singleShot(
            0,
            &window,
            [&]
            {
                auto* dialog =
                    qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->reject();
            });
        window.applyLaunch(parsed.options, parsed.profileName, false);
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(tabs->currentIndex(), 0);

        // CLI/env/stdin launches must not overwrite profiles.json.
        QFile afterFile(profilesPath);
        QVERIFY(afterFile.open(QIODevice::ReadOnly));
        QCOMPARE(afterFile.readAll(), profilesBefore);
        window.close();
    }
};
QTEST_MAIN(UiTests)
#include "ui_tests.moc"
