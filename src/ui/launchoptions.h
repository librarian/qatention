#pragma once

#include <QProcessEnvironment>
#include <QStringList>
#include <QVariantMap>

class QIODevice;

namespace aten {
class Profiles;
}

struct LaunchOptions
{
    bool smokeTest = false;
    bool exitRequested = false;
    int exitCode = 0;
    QString message;
    bool hasOverrides = false;
    bool connect = false;
    QString profileName;
    QVariantMap options;
    QStringList warnings;
    QString error;
};

LaunchOptions parseLaunchOptions(
    const QStringList& arguments,
    const QProcessEnvironment& environment,
    const aten::Profiles& profiles,
    QIODevice* stdinDevice = nullptr);
