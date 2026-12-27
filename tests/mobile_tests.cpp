#include "mobile/mobile.h"

#include "mockconsole.h"

#include <QCryptographicHash>
#include <QPainter>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

class MobileTests: public QObject
{
    Q_OBJECT
    QTemporaryDir settingsDir;
private slots:

    void initTestCase()
    {
        QVERIFY(settingsDir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(
            QSettings::IniFormat,
            QSettings::UserScope,
            settingsDir.path());
        QCoreApplication::setOrganizationName("qatention-tests");
        QCoreApplication::setApplicationName("mobile-tests");
        QQuickStyle::setStyle("Material");
        qmlRegisterUncreatableType<aten::Session>(
            "Qatention.Native",
            1,
            0,
            "Session",
            "Test session");
        qmlRegisterType<MobileVideo>("Qatention.Native", 1, 0, "ConsoleVideo");
    }

    void marginsAndPannedInput()
    {
        MockConsole server;
        server.connectSession();
        MobileVideo video;
        video.setWidth(400);
        video.setHeight(500);
        video.setSession(&server.session);
        emit server.session.frameReady(QImage(640, 480, QImage::Format_RGB32));
        video.pointer(200, 20, true);
        video.pointer(200, 200, true);
        video.pointer(200, 200, false);
        video.pointer(200, 250, true);
        video.pointer(200, 450, false);
        video.pointer(100, 250, true);
        video.setWidth(0);
        video.pointer(100, 250, false);
        video.setWidth(400);
        video.setTargetRect(QRectF(-300, -100, 1280, 960));
        video.pointer(100, 50, true);
        video.pointer(100, 50, false);
        server.compareInput(
            aten::pointerEvent(320, 240, 1) + aten::pointerEvent(320, 479, 0) +
            aten::pointerEvent(160, 240, 1) + aten::pointerEvent(160, 240, 0) +
            aten::pointerEvent(200, 75, 1) + aten::pointerEvent(200, 75, 0));
    }

    void signalLossReleasesDrag()
    {
        MockConsole server;
        server.connectSession();
        QVERIFY(server.session.connected());
        MobileVideo video;
        video.setWidth(640);
        video.setHeight(480);
        video.setSession(&server.session);
        QImage frame(640, 480, QImage::Format_ARGB32);
        frame.fill(Qt::black);
        server.session.frameReady(frame);
        video.pointer(10, 10, true);
        server.compareInput(aten::pointerEvent(10, 10, 1));
        server.session.clearFrame();
        video.pointer(10, 10, false);
        server.compareInput(aten::pointerEvent(10, 10, 0));
    }

    void explicitlyForgetHostTrust()
    {
        QSettings settings;
        const QString key =
            "consoleTrust/" + QString::fromLatin1(
                                  QCryptographicHash::hash(
                                      "bmc.example",
                                      QCryptographicHash::Sha256)
                                      .toHex());
        settings.setValue(
            key,
            QVariantMap{{"host", "bmc.example"}, {"sha256", "old"}});
        settings.setValue("consoleTrust/unrelated", "keep");
        settings.sync();
        Mobile mobile;
        mobile.forgetConsoleTrust("https://BMC.EXAMPLE/");
        settings.sync();
        QVERIFY(!settings.contains(key));
        QCOMPARE(
            settings.value("consoleTrust/unrelated").toString(),
            QString("keep"));
        settings.clear();
    }

    void phoneLayoutAndRenderedFrame()
    {
        // Destroy the input device after the window and its delivery agent.
        std::unique_ptr<QPointingDevice> touchDevice;
        Mobile mobile;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("mobile", &mobile);
        engine.rootContext()->setContextProperty("connection", &mobile.session);
        engine.rootContext()->setContextProperty("debugLog", &mobile.log);
        engine.loadFromModule("MobileTest", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window =
            qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(393, 800);
        auto* dialog = window->findChild<QObject*>("connectDialog");
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        auto* video = window->findChild<MobileVideo*>("consoleVideo");
        auto* viewport = window->findChild<QQuickItem*>("consoleViewport");
        auto* keyboard = window->findChild<QQuickItem*>("keyboard");
        QVERIFY(video && viewport && keyboard);
        QImage frame(1024, 768, QImage::Format_RGB32);
        frame.fill(Qt::green);
        emit mobile.session.frameReady(frame);
        QTest::qWait(250);
        QCOMPARE(qRound(viewport->width()), 393);
        QCOMPARE(qRound(video->width()), 393);
        auto image = window->grabWindow();
        QVERIFY(!image.isNull());
        const auto ratio = image.width() / 393.0;
        const auto middle = video->mapToScene(QPointF(0, video->height() / 2));
        QCOMPARE(
            image.pixelColor(int(5 * ratio), int(middle.y() * ratio)),
            QColor(Qt::green));
        QCOMPARE(
            image.pixelColor(int(388 * ratio), int(middle.y() * ratio)),
            QColor(Qt::green));
        const auto screenshot =
            qEnvironmentVariable("QATENTION_TEST_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            QVERIFY(image.save(screenshot));
        }
        int keys = 0;
        for (auto* child: keyboard->childItems()) {
            if (child->property("text").isValid()) {
                ++keys;
                QVERIFY(child->x() >= 0);
                QVERIFY(child->x() + child->width() <= keyboard->width() + 0.1);
            }
        }
        QCOMPARE(keys, 74);
        QVERIFY(
            QMetaObject::invokeMethod(
                viewport,
                "zoomAt",
                Q_ARG(QVariant, 2.0),
                Q_ARG(QVariant, 196.5),
                Q_ARG(QVariant, 100.0)));
        QCOMPARE(viewport->property("zoom").toDouble(), 2.0);
        QTest::qWait(30);
        QCOMPARE(video->width(), viewport->width());
        QCOMPARE(video->height(), viewport->height());
        QVERIFY(video->targetRect().width() > viewport->width());
        QVERIFY(QMetaObject::invokeMethod(viewport, "fit"));
        QCOMPARE(viewport->property("contentX").toDouble(), 0.0);
        QCOMPARE(qRound(video->width()), 393);
        touchDevice.reset(QTest::createTouchDevice());
        auto* device = touchDevice.get();
        const int cy = qRound(
            viewport->mapToScene(QPointF(0, viewport->height() / 2)).y());
        QTest::touchEvent(window, device)
            .press(0, QPoint(140, cy), window)
            .press(1, QPoint(250, cy), window);
        QTest::qWait(30);
        QTest::touchEvent(window, device)
            .move(0, QPoint(100, cy), window)
            .move(1, QPoint(290, cy), window);
        QTest::qWait(30);
        QTest::touchEvent(window, device)
            .move(0, QPoint(60, cy), window)
            .move(1, QPoint(330, cy), window);
        QTest::qWait(30);
        QTest::touchEvent(window, device)
            .release(0, QPoint(60, cy), window)
            .release(1, QPoint(330, cy), window);
        QTRY_VERIFY(viewport->property("zoom").toDouble() > 1.1);
        const auto oldX = viewport->property("contentX").toDouble();
        QTest::touchEvent(window, device).press(0, QPoint(240, cy), window);
        QTest::qWait(30);
        QTest::touchEvent(window, device).move(0, QPoint(180, cy), window);
        QTest::qWait(30);
        QTest::touchEvent(window, device).move(0, QPoint(110, cy), window);
        QTest::qWait(30);
        QTest::touchEvent(window, device).release(0, QPoint(110, cy), window);
        QTRY_VERIFY(viewport->property("contentX").toDouble() > oldX);
    }

    void profilesPersistAndRemainSeparate()
    {
        QSettings().clear();
        Mobile mobile;
        mobile.connectTo(
            "first.invalid",
            "alice",
            "fixture-password",
            false,
            true);
        mobile.disconnectSession();
        mobile.connectTo(
            "second.invalid",
            "bob",
            "fixture-password",
            true,
            false);
        mobile.disconnectSession();
        QCOMPARE(mobile.profiles().size(), 2);
        for (const auto& entry: mobile.profiles()) {
            QVERIFY(!entry.toMap().contains("password"));
        }
        mobile.connectTo(
            "first.invalid",
            "alice",
            "new-fixture-password",
            true,
            true);
        mobile.disconnectSession();
        QCOMPARE(mobile.profiles().size(), 2);
        Mobile restored;
        QCOMPARE(restored.profiles().size(), 2);
        QVERIFY(restored.profiles()[0].toMap().value("unverified").toBool());
        restored.removeProfile("first.invalid", "alice");
        QCOMPARE(restored.profiles().size(), 1);
        QCOMPARE(
            restored.profiles()[0].toMap().value("host").toString(),
            QString("second.invalid"));
        Mobile afterDelete;
        QCOMPARE(afterDelete.profiles().size(), 1);
        QSettings().clear();
    }

    void sceneFit()
    {
        QQuickWindow window;
        window.resize(400, 500);
        aten::Session session;
        MobileVideo video(window.contentItem());
        video.setWidth(400);
        video.setHeight(500);
        video.setSession(&session);
        QImage source(1024, 768, QImage::Format_RGB32);
        source.fill(Qt::green);
        emit session.frameReady(source);
        window.show();
        QTest::qWait(200);
        const auto image = window.grabWindow();
        QVERIFY(!image.isNull());
        const auto ratio = image.width() / 400.0;
        QCOMPARE(
            image.pixelColor(int(390 * ratio), int(250 * ratio)),
            QColor(Qt::green));
        QCOMPARE(
            image.pixelColor(int(10 * ratio), int(250 * ratio)),
            QColor(Qt::green));
        QCOMPARE(
            image.pixelColor(int(200 * ratio), int(10 * ratio)),
            QColor(Qt::black));
    }

    void viewPreferencesPersistAndRejectInvalidValues()
    {
        QSettings().clear();
        {
            Mobile mobile;
            QCOMPARE(mobile.viewSettings().value("fps").toInt(), 20);
            QCOMPARE(mobile.viewSettings().value("fullSeconds").toInt(), 5);
            QCOMPARE(mobile.viewSettings().value("mode").toInt(), 0);
            mobile.setViewOption("mode", 444);
            QCOMPARE(mobile.viewSettings().value("mode").toInt(), 444);
            mobile.setViewOption("mode", 0);
            QCOMPARE(mobile.viewSettings().value("mode").toInt(), 0);
            mobile.setViewOption("fps", 30);
            mobile.setViewOption("fullSeconds", -1);
            mobile.setViewOption("quality", 6);
            mobile.setViewOption("mode", 422);
            mobile.setViewOption("smooth", true);
            mobile.setViewOption("actualSize", true);
            mobile.setViewOption("keyboard", false);
            const auto valid = mobile.viewSettings();
            mobile.setViewOption("fps", -10);
            mobile.setViewOption("fullSeconds", 42);
            mobile.setViewOption("quality", 12);
            mobile.setViewOption("mode", 123);
            mobile.setViewOption("mode", "invalid");
            mobile.setViewOption("unknown", true);
            QCOMPARE(mobile.viewSettings(), valid);
            mobile.background(false);
            mobile.background(true);
            QCOMPARE(mobile.viewSettings(), valid);
            QVERIFY(!mobile.mediaBusy());
            mobile.mountIso(QUrl::fromLocalFile("/missing.iso"));
            mobile.power(2);
            QVERIFY(!mobile.session.busy());
            QVERIFY(!mobile.mediaBusy());
        }
        Mobile restored;
        QCOMPARE(restored.viewSettings().value("fps").toInt(), 30);
        QCOMPARE(restored.viewSettings().value("fullSeconds").toInt(), -1);
        QCOMPARE(restored.viewSettings().value("quality").toInt(), 6);
        QCOMPARE(restored.viewSettings().value("mode").toInt(), 422);
        QVERIFY(restored.viewSettings().value("smooth").toBool());
        QVERIFY(restored.viewSettings().value("actualSize").toBool());
        QVERIFY(!restored.viewSettings().value("keyboard").toBool());
        QSettings().clear();
    }

    void settingsDialogsAndKeyboardVisibility()
    {
        QSettings().setValue("mobileView/mode", "0");
        QSettings().setValue("mobileView/fps", "30");
        QSettings().setValue("mobileView/fullSeconds", "5");
        QSettings().setValue("mobileView/keyboard", "false");
        QSettings().setValue("mobileView/smooth", "false");
        QSettings().setValue("mobileView/actualSize", "false");
        Mobile mobile;
        const auto view = mobile.viewSettings();
        for (const auto* key: {"fps", "fullSeconds", "mode", "quality"}) {
            QCOMPARE(view.value(key).typeId(), int(QMetaType::Int));
        }
        for (const auto* key: {"keyboard", "smooth", "actualSize"}) {
            QCOMPARE(view.value(key).typeId(), int(QMetaType::Bool));
            QVERIFY(!view.value(key).toBool());
        }
        QQmlApplicationEngine engine;
        QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        engine.rootContext()->setContextProperty("mobile", &mobile);
        engine.rootContext()->setContextProperty("connection", &mobile.session);
        engine.rootContext()->setContextProperty("debugLog", &mobile.log);
        engine.loadFromModule("MobileTest", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window =
            qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(393, 800);
        QVERIFY(
            QMetaObject::invokeMethod(
                window->findChild<QObject*>("connectDialog"),
                "close"));
        auto* keyboard = window->findChild<QQuickItem*>("keyboard");
        auto* viewport = window->findChild<QQuickItem*>("consoleViewport");
        QVERIFY(keyboard && viewport);
        QVERIFY(!keyboard->isVisible());
        mobile.setViewOption("keyboard", true);
        QTRY_VERIFY(keyboard->isVisible());
        auto* quality = window->findChild<QQuickItem*>("qualityChoice");
        QVERIFY(quality);
        QVERIFY(!quality->isEnabled());
        mobile.setViewOption("mode", 422);
        QTRY_VERIFY(quality->isEnabled());
        mobile.setViewOption("mode", 0);
        QTRY_VERIFY(!quality->isEnabled());
        auto* video = window->findChild<MobileVideo*>("consoleVideo");
        QVERIFY(video);
        QImage frame(1024, 768, QImage::Format_RGB32);
        frame.fill(Qt::green);
        emit mobile.session.frameReady(frame);
        QTest::qWait(50);
        const auto oldHeight = viewport->height();
        mobile.setViewOption("keyboard", false);
        QTRY_VERIFY(!keyboard->isVisible());
        QTRY_VERIFY(viewport->height() > oldHeight);
        mobile.setViewOption("actualSize", true);
        const auto dpr = window->devicePixelRatio();
        QTRY_COMPARE(qRound(video->targetRect().width() * dpr), 1024);
        QCOMPARE(video->width(), viewport->width());
        QImage small(160, 120, QImage::Format_RGB32);
        small.fill(Qt::green);
        emit mobile.session.frameReady(small);
        QTRY_COMPARE(qRound(video->targetRect().width() * dpr), 160);
        QTRY_COMPARE(qRound(video->targetRect().height() * dpr), 120);
        QImage rendered(
            int(video->width()),
            int(video->height()),
            QImage::Format_RGB32);
        QPainter painter(&rendered);
        video->paint(&painter);
        painter.end();
        QCOMPARE(
            rendered.pixelColor(5, rendered.height() / 2),
            QColor(Qt::black));
        QCOMPARE(
            rendered.pixelColor(rendered.width() / 2, rendered.height() / 2),
            QColor(Qt::green));

        QImage large(1920, 1080, QImage::Format_RGB32);
        large.fill(Qt::red);
        {
            QPainter p(&large);
            p.fillRect(960, 0, 960, 1080, Qt::blue);
        }
        emit mobile.session.frameReady(large);
        QVERIFY(viewport->setProperty("zoom", 8.0));
        QTRY_COMPARE(qRound(video->targetRect().width() * dpr), 15360);
        QCOMPARE(video->width(), viewport->width());
        QCOMPARE(video->height(), viewport->height());
        const auto right =
            viewport->property("contentWidth").toDouble() - viewport->width();
        QVERIFY(viewport->setProperty("contentX", right));
        QTRY_COMPARE(video->targetRect().left(), -right);
        painter.begin(&rendered);
        video->paint(&painter);
        painter.end();
        QCOMPARE(rendered.pixelColor(10, 10), QColor(Qt::blue));
        QVERIFY(QMetaObject::invokeMethod(viewport, "fit"));
        emit mobile.session.frameReady(frame);
        mobile.setViewOption("smooth", true);
        QTRY_VERIFY(video->smooth());
        mobile.setViewOption("actualSize", false);
        QTRY_COMPARE(qRound(video->width()), 393);
        for (const auto& size: {QSize(393, 800), QSize(800, 393)}) {
            window->resize(size);
            for (const auto* name:
                 {"viewDialog",
                  "mediaDialog",
                  "powerDialog",
                  "forgetTrustConfirm"})
            {
                auto* dialog = window->findChild<QObject*>(name);
                QVERIFY(dialog);
                QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
                QTest::qWait(100);
                QVERIFY(dialog->property("height").toReal() < window->height());
                QVERIFY(dialog->property("width").toReal() < window->width());
                const auto screenshot =
                    qEnvironmentVariable("QATENTION_SETTINGS_SCREENSHOT");
                if (!screenshot.isEmpty() &&
                    QString::fromLatin1(name) == "viewDialog" &&
                    size.width() == 393)
                {
                    QVERIFY(window->grabWindow().save(screenshot));
                }
                QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            }
        }
        QCOMPARE(warnings.size(), 0);
        QSettings().clear();
    }

    void fitZoomPanAndResize()
    {
        aten::Session session;
        MobileVideo video;
        video.setWidth(400);
        video.setHeight(300);
        video.setSession(&session);
        QImage source(800, 400, QImage::Format_RGB32);
        source.fill(Qt::red);
        {
            QPainter p(&source);
            p.fillRect(400, 0, 400, 400, Qt::blue);
        }
        emit session.frameReady(source);
        auto render = [&]
        {
            QImage image(
                int(video.width()),
                int(video.height()),
                QImage::Format_RGB32);
            QPainter painter(&image);
            video.paint(&painter);
            return image;
        };
        auto image = render();
        QCOMPARE(image.pixelColor(200, 0), QColor(Qt::black));
        QCOMPARE(image.pixelColor(100, 100), QColor(Qt::red));
        QCOMPARE(image.pixelColor(300, 100), QColor(Qt::blue));
        QCOMPARE(image.pixelColor(200, 299), QColor(Qt::black));
        video.adjustView(2, 0, 0);
        QCOMPARE(video.zoom(), 2.0);
        QCOMPARE(render().pixelColor(100, 0), QColor(Qt::red));
        video.adjustView(1, 10000, 10000);
        QCOMPARE(render().pixelColor(399, 299), QColor(Qt::red));
        video.adjustView(1, -10000, -10000);
        QCOMPARE(render().pixelColor(0, 0), QColor(Qt::blue));
        video.adjustView(100, 0, 0);
        QCOMPARE(video.zoom(), 8.0);
        video.fit();
        QCOMPARE(video.zoom(), 1.0);
        video.setWidth(200);
        video.setHeight(400);
        image = render();
        QCOMPARE(image.pixelColor(100, 149), QColor(Qt::black));
        QCOMPARE(image.pixelColor(50, 200), QColor(Qt::red));
        QCOMPARE(image.pixelColor(150, 200), QColor(Qt::blue));
        QCOMPARE(image.pixelColor(100, 250), QColor(Qt::black));
        video.adjustView(4, 0, 0);
        QImage resized(640, 480, QImage::Format_RGB32);
        resized.fill(Qt::green);
        emit session.frameReady(resized);
        QCOMPARE(video.zoom(), 1.0);
        QCOMPARE(render().pixelColor(100, 200), QColor(Qt::green));
    }
};
QTEST_MAIN(MobileTests)
#include "mobile_tests.moc"
