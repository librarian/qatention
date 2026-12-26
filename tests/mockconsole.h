#pragma once
#include "core/session.h"

#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>

// Local plaintext ATEN peer for input regressions; no BMC or credentials
// needed.
struct MockConsole
{
    QTcpServer listener;
    aten::Session session;
    QTcpSocket* peer = nullptr;

    void compareInput(const QByteArray& expected)
    {
        // Slow window activation can put keepalives between input records.
        // Match only complete control messages at record boundaries.
        QByteArray input;
        const auto heartbeat = aten::consoleHeartbeat();
        const auto readInput = [&]
        {
            while (peer->bytesAvailable()) {
                const auto prefix = peer->peek(heartbeat.size());
                if (heartbeat.startsWith(prefix)) {
                    if (prefix.size() < heartbeat.size()) {
                        return false;
                    }
                    peer->read(heartbeat.size());
                } else if (prefix[0] == 0x37) {
                    peer->read(1);   // Periodic power query.
                } else {
                    if (peer->bytesAvailable() < 18) {
                        return false;
                    }
                    input += peer->read(18);
                }
            }
            return input.size() >= expected.size();
        };
        QTRY_VERIFY(readInput());
        QCOMPARE(input, expected);
    }

    void connectSession()
    {
        connectSession(session);
        session.setStreaming(false, 100, 5);
    }

    void connectSession(aten::Session& target, int mode = 0)
    {
        using namespace aten;
        QVERIFY(listener.listen(QHostAddress::LocalHost));
        target.open(
            {{"host", "127.0.0.1"},
             {"user", "fixture"},
             {"password", "fixture"},
             {"autoArm", false},
             {"tls", false},
             {"port", listener.serverPort()}});
        QTRY_VERIFY(listener.hasPendingConnections());
        peer = listener.nextPendingConnection();
        peer->write("RFB 003.008\n");
        QTRY_VERIFY(peer->bytesAvailable() >= 12);
        peer->readAll();
        // One offered security type (16), followed by its 24-byte challenge.
        peer->write(QByteArray::fromHex("0110") + QByteArray(24, 0));
        QTRY_VERIFY(peer->bytesAvailable() >= 49);
        peer->readAll();
        QByteArray initialization(36, 0);
        put16(initialization, 0, 640);
        put16(initialization, 2, 480);
        peer->write(
            QByteArray(4, 0) + initialization);   // Auth success + ServerInit.
        QTRY_VERIFY(target.connected());
        // ClientInit, ATEN startup, optional display settings, one full frame.
        const auto expected =
            QByteArray(1, 0) + consoleStartup() +
            (mode ? displaySettings(11, mode) : QByteArray()) +
            updateRequest({640, 480}, false);
        QTRY_VERIFY(peer->bytesAvailable() >= expected.size());
        QCOMPARE(peer->readAll(), expected);
    }
};
