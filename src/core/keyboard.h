#pragma once
#include <QList>
#include <QString>

namespace aten {
QStringList keyboardLayouts();
QList<quint32> characterKeys(QChar character, const QString& layout);
}   // namespace aten
