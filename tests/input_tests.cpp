#include "core/keyboard.h"
#include "mockconsole.h"
#include "ui/console.h"

#include <QKeyEvent>
#include <QLineEdit>
#include <QVBoxLayout>

class InputTests: public QObject
{
    Q_OBJECT
private slots:

    void layoutCharacters()
    {
        using aten::characterKeys;
        QCOMPARE(characterKeys('@', "us"), QList<quint32>({0xe1, 0x1f}));
        QCOMPARE(characterKeys('@', "gb"), QList<quint32>({0xe1, 0x34}));
        QCOMPARE(characterKeys('@', "nl"), QList<quint32>({0x35}));
        QCOMPARE(characterKeys('@', "de"), QList<quint32>({0xe6, 0x14}));
        QCOMPARE(characterKeys('a', "fr"), QList<quint32>({0x14}));
        QCOMPARE(characterKeys(u'ñ', "es"), QList<quint32>({0x33}));
        QCOMPARE(characterKeys(u'è', "it"), QList<quint32>({0x2f}));
        QCOMPARE(characterKeys(u'Ł', "pl"), QList<quint32>({0xe1, 0xe6, 0xf}));
        QCOMPARE(characterKeys(u'ї', "ua"), QList<quint32>({0x30}));
        QCOMPARE(characterKeys(u'Я', "ru"), QList<quint32>({0xe1, 0x1d}));
        QVERIFY(characterKeys(u'Я', "us").isEmpty());
    }

    void physicalKeys_data()
    {
        QTest::addColumn<int>("key");
        QTest::addColumn<int>("scanCode");
        QTest::addColumn<int>("modifiers");
        QTest::addColumn<quint32>("usage");
        // Columns hold platform-native scan codes, not just semantic Qt keys.
#ifdef Q_OS_WIN
        constexpr int rightControl = 0x11d, rightShift = 54, keypadOne = 79;
#else
        constexpr int rightControl = 105, rightShift = 62, keypadOne = 87;
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
        QTest::newRow("right-control")
            << int(Qt::Key_Control) << rightControl << int(Qt::ControlModifier)
            << quint32(0xe4);
        QTest::newRow("right-shift") << int(Qt::Key_Shift) << rightShift
                                     << int(Qt::ShiftModifier) << quint32(0xe5);
        QTest::newRow("keypad-numlock-on")
            << int(Qt::Key_1) << keypadOne << int(Qt::KeypadModifier)
            << quint32(0x59);
        QTest::newRow("keypad-numlock-off")
            << int(Qt::Key_End) << keypadOne << int(Qt::KeypadModifier)
            << quint32(0x59);
#endif
        QTest::newRow("keypad-semantic-enter")
            << int(Qt::Key_Enter) << 0 << int(Qt::KeypadModifier)
            << quint32(0x58);
        QTest::newRow("keypad-semantic-divide")
            << int(Qt::Key_Slash) << 0 << int(Qt::KeypadModifier)
            << quint32(0x54);
    }

    void physicalKeys()
    {
        QFETCH(int, key);
        QFETCH(int, scanCode);
        QFETCH(int, modifiers);
        QFETCH(quint32, usage);
        MockConsole server;
        server.connectSession();
        QVERIFY(server.session.connected());
        Console console;
        console.setSession(&server.session);
        QKeyEvent press(
            QEvent::KeyPress,
            key,
            Qt::KeyboardModifiers(modifiers),
            quint32(scanCode),
            0,
            0);
        QKeyEvent release(
            QEvent::KeyRelease,
            key,
            Qt::KeyboardModifiers(modifiers),
            quint32(scanCode),
            0,
            0);
        QApplication::sendEvent(&console, &press);
        QApplication::sendEvent(&console, &release);
        server.compareInput(
            aten::keyEvent(usage, true) + aten::keyEvent(usage, false));
    }

    void shiftTabStaysRemote()
    {
        MockConsole server;
        server.connectSession();
        QVERIFY(server.session.connected());
        QWidget container;
        QVBoxLayout layout(&container);
        Console console;
        QLineEdit otherFocusableWidget;
        layout.addWidget(&otherFocusableWidget);
        layout.addWidget(&console);
        console.setSession(&server.session);
        container.show();
        console.setFocus();
        // Reproduce slow Wine window activation with a heartbeat pending.
        QTRY_VERIFY(
            server.peer->bytesAvailable() >= aten::consoleHeartbeat().size());
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Backtab, Qt::ShiftModifier);
        QKeyEvent release(
            QEvent::KeyRelease,
            Qt::Key_Backtab,
            Qt::ShiftModifier);
        QApplication::sendEvent(&console, &press);
        QApplication::sendEvent(&console, &release);
        server.compareInput(
            aten::keyEvent(0x2b, true) + aten::keyEvent(0x2b, false));
        QVERIFY(console.hasFocus());
    }

    void remoteModifiers()
    {
        MockConsole server;
        server.connectSession();
        Console console;
        console.setSession(&server.session);
        QTest::keyClick(
            &console,
            Qt::Key_F1,
            Qt::ControlModifier | Qt::AltModifier);
        using aten::keyEvent;
        const auto expected = keyEvent(0xe0, true) + keyEvent(0xe2, true) +
                              keyEvent(0x3a, true) + keyEvent(0x3a, false) +
                              keyEvent(0xe2, false) + keyEvent(0xe0, false);
        server.compareInput(expected);
    }

    void marginClicksAndDragRelease()
    {
        MockConsole server;
        server.connectSession();
        Console console;
        console.resize(800, 480);
        console.setSession(&server.session);
        emit server.session.frameReady(QImage(640, 480, QImage::Format_RGB32));
        QTest::mouseClick(&console, Qt::LeftButton, {}, QPoint(10, 100));
        QTest::mouseClick(&console, Qt::RightButton, {}, QPoint(780, 100));
        QTest::mousePress(&console, Qt::LeftButton, {}, QPoint(120, 100));
        QTest::mouseRelease(&console, Qt::LeftButton, {}, QPoint(780, 120));
        server.compareInput(
            aten::pointerEvent(40, 100, 1) + aten::pointerEvent(639, 120, 0));
    }

    void modifierClickAndFocusLoss()
    {
        MockConsole server;
        server.connectSession();
        Console console;
        console.resize(640, 480);
        console.setSession(&server.session);
        server.session.frameReady(QImage(640, 480, QImage::Format_RGB32));

        QTest::keyPress(&console, Qt::Key_Alt);
        QFocusEvent lost(QEvent::FocusOut);
        QApplication::sendEvent(&console, &lost);
        QTest::keyRelease(&console, Qt::Key_Alt);
        QTest::keyPress(&console, Qt::Key_Control);
        QTest::mouseClick(
            &console,
            Qt::LeftButton,
            Qt::ControlModifier,
            QPoint(10, 10));
        QTest::keyRelease(&console, Qt::Key_Control);
        const auto expected =
            aten::keyEvent(0xe0, true) + aten::pointerEvent(10, 10, 1) +
            aten::pointerEvent(10, 10, 0) + aten::keyEvent(0xe0, false);
        server.compareInput(expected);
    }

    void f11StaysRemote()
    {
        MockConsole server;
        server.connectSession();
        Console console;
        console.setSession(&server.session);
        QKeyEvent f11(QEvent::ShortcutOverride, Qt::Key_F11, Qt::NoModifier);
        f11.ignore();
        QApplication::sendEvent(&console, &f11);
        QVERIFY(f11.isAccepted());
        QTest::keyClick(&console, Qt::Key_F11);
        server.compareInput(
            aten::keyEvent(0x44, true) + aten::keyEvent(0x44, false));
        QKeyEvent fullScreen(
            QEvent::ShortcutOverride,
            Qt::Key_Return,
            Qt::ControlModifier | Qt::AltModifier);
        fullScreen.ignore();
        QApplication::sendEvent(&console, &fullScreen);
        QVERIFY(!fullScreen.isAccepted());
    }
};
QTEST_MAIN(InputTests)
#include "input_tests.moc"
