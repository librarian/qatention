#include "captureagent.h"

#include "core/input.h"
#include "core/keyboard.h"
#include "core/ocr.h"

#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QtConcurrentRun>

#include <iostream>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

namespace {
QList<quint32> keyChord(const QString& name)
{
    // Use Qt portable shortcut names with common long forms for BIOS keys.
    auto parts = name.split('+');
    auto& key = parts.last();
    if (key.compare("Delete", Qt::CaseInsensitive) == 0) {
        key = "Del";
    } else if (key.compare("Escape", Qt::CaseInsensitive) == 0) {
        key = "Esc";
    }
    const auto sequence =
        QKeySequence::fromString(parts.join('+'), QKeySequence::PortableText);
    if (sequence.count() != 1) {
        return {};
    }
    const auto combination = sequence[0];
    const auto usage = aten::usageFor(combination.key());
    const auto modifiers = combination.keyboardModifiers();
    if (!usage || modifiers.testFlag(Qt::KeypadModifier)) {
        return {};
    }
    QList<quint32> keys;
    for (const auto& [flag, code]:
         {std::pair{Qt::ControlModifier, 0xe0U},
          std::pair{Qt::ShiftModifier, 0xe1U},
          std::pair{Qt::AltModifier, 0xe2U},
          std::pair{Qt::MetaModifier, 0xe3U}})
    {
        if (modifiers.testFlag(flag)) {
            keys.append(code);
        }
    }
    keys.append(usage);
    return keys;
}

// Read only available bytes. A partial JSON line must not stall KVM keepalives.
qint64 readInput(char* bytes, int size)
{
#ifdef Q_OS_WIN
    const auto handle = GetStdHandle(STD_INPUT_HANDLE);
    if (GetFileType(handle) == FILE_TYPE_PIPE) {
        DWORD available = 0;
        if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) {
            return -1;
        }
        if (!available) {
            return 0;
        }
    } else if (GetFileType(handle) != FILE_TYPE_DISK) {
        std::cerr << "--agent requires piped or redirected stdin on Windows\n";
        return -1;
    }
    DWORD count = 0;
    if (ReadFile(handle, bytes, DWORD(size), &count, nullptr) && count) {
        return count;
    }
    return -1;
#else
    pollfd descriptor{STDIN_FILENO, POLLIN, 0};
    if (poll(&descriptor, 1, 0) <= 0) {
        return 0;
    }
    const auto count = read(STDIN_FILENO, bytes, size_t(size));
    return count > 0 ? count : -1;
#endif
}

QJsonObject snapshot(
    QJsonObject response,
    const QImage& frame,
    bool ocr,
    bool words,
    const QString& language)
{
    if (ocr) {
        const auto result = aten::recognizeScreen(frame, language, words);
        if (!result.error.isEmpty()) {
            response["error"] = result.error;
        } else {
            response["screenText"] = result.text;
            if (words) {
                QJsonArray boxes;
                for (const auto& word: result.words) {
                    const auto box =
                        word.bounds.toAlignedRect().intersected(frame.rect());
                    boxes.append(
                        QJsonObject{
                            {"text", word.text},
                            {"line", word.line},
                            {"x", box.x()},
                            {"y", box.y()},
                            {"width", box.width()},
                            {"height", box.height()}});
                }
                response["words"] = boxes;
            }
        }
    } else {
        QBuffer png;
        if (!png.open(QIODevice::WriteOnly) || !frame.save(&png, "PNG")) {
            response["error"] = "Could not encode screenshot";
        } else {
            response["pngBase64"] = QString::fromLatin1(png.data().toBase64());
        }
    }
    return response;
}
}   // namespace

CaptureAgent::CaptureAgent(
    aten::Session& connection,
    int timeoutMs,
    std::function<void(int)> done,
    QString language,
    QString keyboard)
    : session(connection)
    , finish(std::move(done))
    , defaultLanguage(std::move(language))
    , defaultLayout(std::move(keyboard))
{
    input.setInterval(25);
    mouseTimer.setInterval(20);
    connect(&mouseTimer, &QTimer::timeout, this, &CaptureAgent::sendMouseStep);
    typing.setInterval(20);
    connect(
        &typing,
        &QTimer::timeout,
        this,
        [this]
        {
            if (!session.canSendInput()) {
                typing.stop();
                text.clear();
                reply({{"error", "Keyboard control lost"}, {"typed", typed}});
                return;
            }
            session.combo(aten::characterKeys(text[typed], layout));
            if (++typed == text.size()) {
                typing.stop();
                text.clear();
                reply({{"typed", typed}});
            }
        });
    refreshTimeout.setSingleShot(true);
    refreshTimeout.setInterval(timeoutMs);
    connect(&input, &QTimer::timeout, this, &CaptureAgent::pollInput);
    connect(
        &refreshTimeout,
        &QTimer::timeout,
        this,
        [this] { reply({{"error", "Timed out waiting for a new frame"}}); });
    connect(
        &worker,
        &QFutureWatcher<QJsonObject>::finished,
        this,
        [this]
        {
            if (ready()) {
                reply(worker.result());
            }
        });
    connect(
        &session,
        &aten::Session::clearFrame,
        this,
        [this] { latest = {}; });
    connect(
        &session,
        &aten::Session::frameReady,
        this,
        [this](const QImage& frame, bool standby)
        {
            latest = frame;
            provisional = standby;
            ++sequence;
            if (!ready()) {
                input.start();
                auto message = metadata();
                message["event"] = "ready";
                reply(message);
            } else if (refreshTimeout.isActive()) {
                refreshTimeout.stop();
                reply(metadata());
            }
        });
}

void CaptureAgent::stop()
{
    input.stop();
    if (mouseTimer.isActive()) {
        mouseTimer.stop();
        session.releaseInput();
    }
    typing.stop();
    refreshTimeout.stop();
    session.disconnect(this);
}

QJsonObject CaptureAgent::metadata() const
{
    return {
        {"frame", sequence},
        {"canSendInput", session.canSendInput()},
        {"width", latest.width()},
        {"height", latest.height()},
        {"provisional", provisional}};
}

void CaptureAgent::reply(QJsonObject response)
{
    if (!requestId.isUndefined()) {
        response["id"] = requestId;
    }
    response["ok"] = !response.contains("error");
    std::cout
        << QJsonDocument(response).toJson(QJsonDocument::Compact).constData()
        << '\n'
        << std::flush;
    pending = false;
    if (!std::cout) {
        finish(1);
    }
}

void CaptureAgent::pollInput()
{
    if (pending) {
        return;
    }
    auto newline = buffer.indexOf('\n');
    if (newline < 0) {
        char bytes[4096];
        const auto count = readInput(bytes, sizeof(bytes));
        if (count < 0) {
            finish(buffer.trimmed().isEmpty() ? 0 : 1);
            return;
        }
        buffer.append(bytes, count);
        newline = buffer.indexOf('\n');
    }
    if ((newline < 0 ? buffer.size() : newline) > 65536) {
        std::cerr << "Agent request exceeds 64 KiB\n";
        finish(1);
    } else if (newline >= 0) {
        const auto line = buffer.left(newline);
        buffer.remove(0, newline + 1);
        request(line);
    }
}

void CaptureAgent::mouse(const QJsonObject& object)
{
    if (!session.canSendInput() || latest.isNull()) {
        reply({{"error", "Mouse control or video unavailable"}});
        return;
    }
    const auto action = object.value("action").toString();
    const QPoint start(
        object.value("x").toInt(-1),
        object.value("y").toInt(-1));
    if (!latest.rect().contains(start)) {
        reply({{"error", "Expected integer x and y inside the current frame"}});
        return;
    }
    QList<PointerStep> steps{{start, 0}};
    if (action == "scroll") {
        const auto ticks = object.value("steps").toInt();
        if (ticks == 0 || ticks < -20 || ticks > 20) {
            reply({{"error", "Expected 1 to 20 signed wheel steps"}});
            return;
        }
        for (int i = 0; i < qAbs(ticks); ++i) {
            steps.append(PointerStep{start, ticks > 0 ? 8 : 16});
            steps.append(PointerStep{start, 0});
        }
    } else if (action == "click" || action == "drag") {
        const auto button = object.contains("button")
                                ? object.value("button").toString()
                                : "left";
        const int mask = button == "left"     ? 1
                         : button == "middle" ? 2
                         : button == "right"  ? 4
                                              : 0;
        if (!mask) {
            reply({{"error", "Expected left, middle or right button"}});
            return;
        }
        if (action == "click") {
            const int count =
                object.contains("count") ? object.value("count").toInt() : 1;
            if (count != 1 && count != 2) {
                reply({{"error", "Click count must be 1 or 2"}});
                return;
            }
            for (int i = 0; i < count; ++i) {
                steps.append(PointerStep{start, mask});
                steps.append(PointerStep{start, 0});
            }
        } else {
            const QPoint end(
                object.value("toX").toInt(-1),
                object.value("toY").toInt(-1));
            if (!latest.rect().contains(end)) {
                reply(
                    {{"error",
                      "Expected integer toX and toY inside the current "
                      "frame"}});
                return;
            }
            const QPoint delta = end - start;
            const int segments =
                qBound(1, (delta.manhattanLength() + 31) / 32, 30);
            for (int i = 0; i <= segments; ++i) {
                steps.append(
                    PointerStep{start + delta * (qreal(i) / segments), mask});
            }
            steps.append(PointerStep{end, 0});
        }
    } else if (action != "move") {
        reply({{"error", "Expected move, click, drag or scroll"}});
        return;
    }
    mouseSteps = std::move(steps);
    mouseSize = latest.size();
    mouseTimer.start();
    sendMouseStep();
}

void CaptureAgent::sendMouseStep()
{
    if (!session.canSendInput() || latest.size() != mouseSize) {
        mouseTimer.stop();
        mouseSteps.clear();
        session.releaseInput();
        reply({{"error", "Mouse control lost or frame size changed"}});
        return;
    }
    const auto step = mouseSteps.takeFirst();
    session.pointer(step.position.x(), step.position.y(), step.mask);
    if (mouseSteps.isEmpty()) {
        mouseTimer.stop();
        reply({});
    }
}

void CaptureAgent::request(const QByteArray& line)
{
    const auto object = QJsonDocument::fromJson(line).object();
    requestId = object.value("id");
    const auto op = object.value("op").toString();
    pending = true;
    if (op == "quit") {
        reply({});
        finish(0);
    } else if (op == "status") {
        auto status = metadata();
        status["layout"] = defaultLayout;
        status["language"] = defaultLanguage;
        status["layouts"] = QJsonArray::fromStringList(aten::keyboardLayouts());
        status["languages"] = QJsonArray::fromStringList(aten::ocrLanguages());
        reply(status);
    } else if ((op == "key" || op == "type") && !session.canSendInput()) {
        reply({{"error", "Keyboard control unavailable"}});
    } else if (op == "key") {
        const auto keys = keyChord(object.value("key").toString());
        if (keys.isEmpty()) {
            reply({{"error", "Expected a single key or shortcut"}});
            return;
        }
        session.combo(keys);
        reply({});
    } else if (op == "type") {
        auto value = object.value("text").toString();
        value.replace("\r\n", "\n").replace('\r', '\n');
        if (value.isEmpty() || value.size() > 4096) {
            reply({{"error", "Expected 1 to 4096 characters"}});
            return;
        }
        layout = object.contains("layout") ? object.value("layout").toString()
                                           : defaultLayout;
        if (!aten::keyboardLayouts().contains(layout)) {
            reply({{"error", "Unknown keyboard layout"}});
            return;
        }
        for (auto c: std::as_const(value)) {
            if (aten::characterKeys(c, layout).isEmpty()) {
                reply(
                    {{"error",
                      "Unsupported character for selected keyboard layout"}});
                return;
            }
        }
        text = std::move(value);
        typed = 0;
        typing.start();
    } else if (op == "mouse") {
        mouse(object);
    } else if (op == "refresh") {
        refreshTimeout.start();
        session.refresh();
    } else if (op != "ocr" && op != "screenshot") {
        reply(
            {{"error",
              "Expected status, refresh, ocr, screenshot, key, type, mouse or "
              "quit"}});
    } else if (latest.isNull()) {
        reply({{"error", "No console frame available"}});
    } else {
        worker.setFuture(
            QtConcurrent::run(
                snapshot,
                metadata(),
                latest,
                op == "ocr",
                object.value("words").toBool(),
                object.contains("language")
                    ? object.value("language").toString()
                    : defaultLanguage));
    }
}
