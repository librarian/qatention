#pragma once

#include <QFuture>
#include <QImage>

namespace aten {
struct ScreenWord
{
    QRectF bounds;
    QString text;
    int line;
};

struct ScreenText
{
    QString text;
    QString error;
    QList<ScreenWord> words{};
    QString selection(qsizetype first, qsizetype last) const;
};

QStringList ocrLanguages();
ScreenText recognizeScreen(
    const QImage& frame,
    const QString& language = "eng",
    bool wordBoxes = false);
QFuture<ScreenText> recognizeScreenAsync(
    QImage frame,
    bool wordBoxes = false,
    QString language = "eng");
}   // namespace aten
