#include "core/ocr.h"
#include "mockconsole.h"
#include "ui/clientselector.h"
#include "ui/mainwindow.h"

#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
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
};
QTEST_MAIN(UiTests)
#include "ui_tests.moc"
