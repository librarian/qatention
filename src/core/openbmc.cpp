#include "session.h"

#include <QBuffer>
#include <QImageReader>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QPainter>

namespace aten {

// X14 authenticates the WebSocket with its viewer cookies. Inside it, the
// server uses RFB 3.8, raw RGBX for the splash and Tight JPEG for live video.
bool Session::consumeOpenBmc()
{
    if (buffer.isEmpty()) {
        return false;
    }
    if (buffer[0] == 2) {
        buffer.remove(0, 1);   // Bell
        return true;
    }
    if (buffer[0] == 10) {
        if (buffer.size() < 2) {
            return false;
        }
        const auto code = quint8(buffer.at(1));
        if (code != 1 && code != 2 && code != 6 && code != 7) {
            throw Error("Supermicro ended this console session");
        }
        buffer.remove(0, 2);
        return true;
    }
    if (buffer[0] != 0) {
        throw Error("Unexpected OpenBMC RFB message");
    }
    if (buffer.size() < 4) {
        return false;
    }
    const int count = be16(buffer, 2);
    if (count > 4096) {
        throw Error("Too many OpenBMC rectangles");
    }
    qsizetype pos = 4;
    bool partialHeader = false;
    if (count == 0 && buffer[1] == 0) {
        // X14 sometimes pads a raw update with zeros up to the length of
        // a JPEG (e.g. 10307 bytes). Coalesce empty updates. An unaligned
        // tail is padding only when followed by a single Tight JPEG at
        // the origin. Never scan past nonzero bytes or inside pixel data.
        qsizetype zeros = 4;
        while (zeros < buffer.size() && buffer[zeros] == 0) {
            ++zeros;
        }
        pos = zeros - zeros % 4;
        if (zeros == buffer.size() && zeros > 4) {
            // Keep at most seven bytes so a split header retains its
            // leading zeros and a complete empty update can still be read.
            pos -= 4;
            partialHeader = true;
        } else if (zeros < buffer.size() && buffer[zeros] == 1) {
            const auto start = zeros - 3;
            if (buffer.size() < start + 17) {
                return false;
            }
            if (be32(buffer, start + 4) == 0 && be32(buffer, start + 12) == 7 &&
                (quint8(buffer[start + 16]) >> 4U) == 9)
            {
                pos = start;
            }
        }
    }
    QImage frame = decoder->image();
    bool hasJpeg = false;
    for (int i = 0; i < count; ++i) {
        if (buffer.size() < pos + 12) {
            return false;
        }
        int x = be16(buffer, pos), y = be16(buffer, pos + 2);
        QSize size(be16(buffer, pos + 4), be16(buffer, pos + 6));
        auto encoding = be32(buffer, pos + 8);
        pos += 12;
        if (size.isEmpty() || x + size.width() > 4096 ||
            y + size.height() > 4096)
        {
            throw Error(QString(
                            "Invalid OpenBMC rectangle %1,%2 %3x%4 encoding %5 "
                            "(rect %6 of %7)")
                            .arg(x)
                            .arg(y)
                            .arg(size.width())
                            .arg(size.height())
                            .arg(encoding)
                            .arg(i + 1)
                            .arg(count)
                            .toStdString());
        }
        if (encoding == 0xffffff21U) {
            if (i + 1 != count) {
                throw Error("Unexpected DesktopSize");
            }
            frame = QImage(size, QImage::Format_RGB32);
            frame.fill(Qt::black);
            hasJpeg = false;
            break;
        }
        QImage tile;
        if (encoding == 0) {
            const int length = size.width() * size.height() * 4;
            if (length > MaxPacket) {
                throw Error("Oversized RGB rectangle");
            }
            if (buffer.size() < pos + length) {
                return false;
            }
            tile = QImage(
                       reinterpret_cast<const uchar*>(buffer.constData() + pos),
                       size.width(),
                       size.height(),
                       QImage::Format_RGBX8888)
                       .copy();
            pos += length;
        } else if (encoding == 7) {
            if (buffer.size() < pos + 2) {
                return false;
            }
            if ((quint32(quint8(buffer[pos++])) >> 4U) != 9) {
                throw Error("Unsupported Tight encoding");
            }
            quint32 length = quint8(buffer[pos++]);
            if (length & 128U) {
                if (buffer.size() <= pos) {
                    return false;
                }
                length =
                    (length & 127U) | (quint32(quint8(buffer[pos++])) << 7U);
                if (length & 16384U) {
                    if (buffer.size() <= pos) {
                        return false;
                    }
                    length = (length & 16383U) |
                             (quint32(quint8(buffer[pos++])) << 14U);
                }
            }
            if (buffer.size() < pos + length) {
                return false;
            }
            QBuffer jpeg;
            jpeg.setData(buffer.mid(pos, length));
            jpeg.open(QIODevice::ReadOnly);
            QImageReader reader(&jpeg, "jpeg");
            reader.setAutoDetectImageFormat(false);
            if (reader.size() != size || !reader.read(&tile)) {
                throw Error("Invalid OpenBMC JPEG");
            }
            hasJpeg = true;
            pos += length;
        } else {
            throw Error("Unsupported OpenBMC rectangle");
        }
        // Some firmware switches between the 800x600 splash and the live
        // image without sending a separate DesktopSize rectangle.
        if (count == 1 && x == 0 && y == 0 &&
            (encoding == 7 || size == frame.size() || size == QSize(800, 600)))
        {
            frame = tile;
        } else {
            if (!frame.rect().contains(QRect(QPoint(x, y), size))) {
                throw Error("OpenBMC rectangle outside screen");
            }
            QPainter painter(&frame);
            painter.drawImage(x, y, tile);
        }
    }
    buffer.remove(0, pos);
    pending = false;
    ++updates;
    videoBytes += quint64(pos);
    if (count) {
        decoder->setFrame(frame);
        ++frames;
        // Raw splash and resize updates precede live Tight JPEG video.
        emit frameReady(frame, !hasJpeg);
    }
    nextFrame.start(frameInterval);
    return !partialHeader;
}

static quint32 keysym(quint32 usage)
{
    if (usage >= 4 && usage <= 29) {
        return 'a' + usage - 4;
    }
    if (usage >= 30 && usage <= 39) {
        return "1234567890"[usage - 30];
    }
    if (usage >= 58 && usage <= 69) {
        return 0xffbe + usage - 58;
    }
    static constexpr quint32 special[] = {
        0xff0d,
        0xff1b,
        0xff08,
        0xff09,
        ' ',
        '-',
        '=',
        '[',
        ']',
        92,
        '#',
        ';',
        39,
        96,
        ',',
        '.',
        '/',
        0xffe5};
    static constexpr quint32 navigation[] = {
        0xff61, 0xff14, 0xff13, 0xff63, 0xff50, 0xff55, 0xffff, 0xff57,
        0xff56, 0xff53, 0xff51, 0xff54, 0xff52, 0xff7f, 0xffaf, 0xffaa,
        0xffad, 0xffab, 0xff8d, 0xffb1, 0xffb2, 0xffb3, 0xffb4, 0xffb5,
        0xffb6, 0xffb7, 0xffb8, 0xffb9, 0xffb0, 0xffae};
    static constexpr quint32 modifiers[] =
        {0xffe3, 0xffe1, 0xffe9, 0xffeb, 0xffe4, 0xffe2, 0xffea, 0xffec};
    if (usage >= 40 && usage < 40 + std::size(special)) {
        return special[usage - 40];
    }
    if (usage >= 70 && usage < 70 + std::size(navigation)) {
        return navigation[usage - 70];
    }
    if (usage >= 224 && usage < 232) {
        return modifiers[usage - 224];
    }
    return 0;
}

void Session::sendKey(quint32 usage, bool down)
{
    if (!openBmc) {
        send(keyEvent(usage, down));
    } else if (const auto key = keysym(usage)) {
        QByteArray event(8, 0);
        event[0] = 4;
        event[1] = down;
        put32(event, 4, key);
        send(event);
    }
}

void Session::sendPointer(int mask)
{
    if (!openBmc) {
        send(pointerEvent(lastPointer.x(), lastPointer.y(), mask));
        return;
    }
    QByteArray event(6, 0);
    event[0] = 5;
    event[1] = char(mask);
    put16(event, 2, quint16(lastPointer.x()));
    put16(event, 4, quint16(lastPointer.y()));
    send(event);
}

void Session::openBmcPower(int command)
{
    powerPoll.restart();
    const QString system = "/redfish/v1/Systems/1";
    QNetworkRequest req(baseUrl.resolved(
        QUrl(command < 0 ? system : system + "/Actions/ComputerSystem.Reset")));
    req.setAttribute(
        QNetworkRequest::RedirectPolicyAttribute,
        QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(
        QNetworkRequest::CookieLoadControlAttribute,
        QNetworkRequest::Manual);
    req.setRawHeader("X-Auth-Token", redfishToken);
    req.setTransferTimeout(15000);
    QNetworkReply* response;
    if (command < 0) {
        if (pollingPower) {
            return;
        }
        pollingPower = true;
        response = web.get(req);
    } else {
        static constexpr const char* actions[] = {
            "ForceOff",
            "On",
            "ForceRestart",
            "GracefulShutdown"};
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        response = web.post(
            req,
            QJsonDocument(QJsonObject{{"ResetType", actions[command]}})
                .toJson());
    }
    guardSupermicroReply(response);
    connect(
        response,
        &QNetworkReply::finished,
        this,
        [this, response, command, epoch = generation]
        {
            response->deleteLater();
            if (epoch != generation) {
                return;
            }
            const int status =
                response->attribute(QNetworkRequest::HttpStatusCodeAttribute)
                    .toInt();
            const bool ok = response->error() == QNetworkReply::NoError &&
                            status >= 200 && status < 300;
            if (command >= 0) {
                emit powerResult(
                    ok ? "Power command accepted"
                       : QString("Power command failed (HTTP %1)").arg(status),
                    ok);
                return;
            }
            pollingPower = false;
            const auto state = ok ? QJsonDocument::fromJson(response->readAll())
                                        .object()["PowerState"]
                                        .toString()
                                  : QString();
            int value = state == "On" ? 1 : state == "Off" ? 0 : -1;
            if (value != powerState) {
                powerState = value;
                emit stateChanged();
            }
        });
}
}   // namespace aten
