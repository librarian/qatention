#include "ocr.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QtConcurrentRun>

namespace aten {
QString ScreenText::selection(qsizetype first, qsizetype last) const
{
    if (first > last) {
        std::swap(first, last);
    }
    QString selected;
    if (first < 0 || last >= words.size()) {
        return selected;
    }
    for (auto i = first; i <= last; ++i) {
        if (i > first) {
            selected += words[i].line == words[i - 1].line ? ' ' : '\n';
        }
        selected += words[i].text;
    }
    return selected;
}

static ScreenText parseWords(const QByteArray& tsv, int scale)
{
    ScreenText result;
    int line = 0;
    for (const auto& row: tsv.split('\n')) {
        const auto fields = row.split('\t');
        if (fields.size() != 12) {
            continue;
        }
        if (fields[0] == "4") {
            ++line;
        } else if (fields[0] == "5") {
            const QRectF box(
                fields[6].toDouble() / scale,
                fields[7].toDouble() / scale,
                fields[8].toDouble() / scale,
                fields[9].toDouble() / scale);
            const auto word = QString::fromUtf8(fields[11]).trimmed();
            if (box.isValid() && !word.isEmpty()) {
                result.words.append(ScreenWord{box, word, line});
            }
        }
    }
    result.text = result.selection(0, result.words.size() - 1);
    return result;
}

QStringList ocrLanguages()
{
    return {"eng", "deu", "fra", "ita", "nld", "pol", "rus", "spa", "ukr"};
}

static ScreenText
recognize(const QImage& frame, bool wordBoxes, const QString& language)
{
    for (const auto& code: language.split('+')) {
        if (!ocrLanguages().contains(code)) {
            return {{}, "Unsupported OCR language"};
        }
    }
    if (frame.isNull()) {
        return {{}, "No console frame available."};
    }
    const auto directory = QCoreApplication::applicationDirPath();
    QString executable = directory + "/tesseract";
#ifdef Q_OS_WIN
    executable += ".exe";
#endif
    QStringList arguments{"stdin", "stdout", "-l", language, "--psm", "6"};
    if (wordBoxes) {
        arguments << "-c" << "tessedit_create_tsv=1";
    }
    QProcess engine;
    if (QFileInfo::exists(executable)) {
        // Relative paths also work with non-ASCII Windows installation paths.
        engine.setWorkingDirectory(directory);
#ifdef Q_OS_MACOS
        const auto data = QFileInfo::exists(directory + "/tessdata")
                              ? "tessdata"
                              : "../Resources/tessdata";
#else
        const auto data = "tessdata";
#endif
        arguments << "--tessdata-dir" << data;
    } else {
        executable = QStandardPaths::findExecutable("tesseract");
    }
    if (executable.isEmpty()) {
        return {
            {},
            "Install Tesseract with the selected language data and add "
            "tesseract to "
            "PATH."};
    }

    // Enlarge small console glyphs without upscaling high-resolution frames.
    auto image = frame.convertToFormat(QImage::Format_Grayscale8);
    if (image.width() <= 1920 && image.height() <= 1080) {
        image = image.scaled(
            image.size() * 2,
            Qt::IgnoreAspectRatio,
            Qt::SmoothTransformation);
    }
    QBuffer pgm;
    if (!pgm.open(QIODevice::WriteOnly) || !image.save(&pgm, "PGM")) {
        return {{}, "Cannot prepare console image for OCR."};
    }

    engine.start(executable, arguments);
    if (!engine.waitForStarted(3000)) {
        return {{}, "Cannot start Tesseract."};
    }
    engine.write(pgm.data());
    engine.closeWriteChannel();
    if (!engine.waitForFinished(15000)) {
        engine.kill();
        engine.waitForFinished();
        return {{}, "Tesseract did not finish within 15 seconds."};
    }
    if (engine.exitStatus() != QProcess::NormalExit || engine.exitCode() != 0) {
        return {
            {},
            "OCR failed. Check Tesseract and the selected language data."};
    }
    const auto output = engine.readAllStandardOutput();
    if (wordBoxes) {
        return parseWords(output, image.width() / frame.width());
    }
    return {QString::fromUtf8(output).trimmed(), {}};
}

ScreenText
recognizeScreen(const QImage& frame, const QString& language, bool wordBoxes)
{
    return recognize(frame, wordBoxes, language);
}

QFuture<ScreenText>
recognizeScreenAsync(QImage frame, bool wordBoxes, QString language)
{
    return QtConcurrent::run(
        recognize,
        std::move(frame),
        wordBoxes,
        std::move(language));
}
}   // namespace aten
