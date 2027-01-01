#include "launchoptions.h"

#include "core/profiles.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QIODevice>

#include <cstdio>
#include <optional>

namespace {
constexpr qsizetype MaxStdinPasswordBytes = 4096;

bool isValidClientMode(const QString& mode)
{
    return mode == "auto" || mode == "current" || mode == "legacy" ||
           mode == "custom";
}

std::optional<int> parsePort(
    const QString& raw,
    const QString& source,
    QString& error)
{
    bool ok = false;
    const int value = raw.trimmed().toInt(&ok);
    if (!ok || value < 1 || value > 65535) {
        error = QString("Invalid %1: expected a port between 1 and 65535.")
                    .arg(source);
        return std::nullopt;
    }
    return value;
}

std::optional<bool> parseBoolEnv(
    const QProcessEnvironment& env,
    const QString& name,
    QString& error)
{
    if (!env.contains(name)) {
        return std::nullopt;
    }
    const QString value = env.value(name).trimmed().toLower();
    if (value.isEmpty()) {
        return std::nullopt;
    }
    if (value == "1" || value == "true" || value == "yes" || value == "on") {
        return true;
    }
    if (value == "0" || value == "false" || value == "no" || value == "off") {
        return false;
    }
    error = QString("Invalid %1: expected 1/0, true/false, yes/no or on/off.")
                .arg(name);
    return std::nullopt;
}

QString readPasswordFromDevice(QIODevice& device, QString& error)
{
    QByteArray line;
    char ch = 0;
    while (device.getChar(&ch)) {
        if (ch == '\n') {
            break;
        }
        if (line.size() >= MaxStdinPasswordBytes) {
            error = "Password on stdin is too long.";
            return {};
        }
        line.append(ch);
    }
    if (line.endsWith('\r')) {
        line.chop(1);
    }
    if (line.isEmpty()) {
        error = "No password received on stdin.";
        return {};
    }
    return QString::fromUtf8(line);
}

QString readPasswordStdin(QIODevice* stdinDevice, QString& error)
{
    if (stdinDevice) {
        return readPasswordFromDevice(*stdinDevice, error);
    }
    QFile file;
    if (!file.open(stdin, QIODevice::ReadOnly)) {
        error = "Cannot read password from stdin.";
        return {};
    }
    return readPasswordFromDevice(file, error);
}

QString envValue(const QProcessEnvironment& env, const QString& name)
{
    return env.value(name);
}

void addOptions(QCommandLineParser& parser)
{
    parser.setApplicationDescription(
        "QATENtion desktop console viewer.\n\n"
        "Connection values may also be supplied via QATENTION_* environment "
        "variables (QATENTION_PROFILE, QATENTION_NAME, QATENTION_HOST, "
        "QATENTION_USER, QATENTION_PASSWORD, QATENTION_PORT, "
        "QATENTION_WEB_PORT, QATENTION_WEB_LOGIN, QATENTION_HTTP, "
        "QATENTION_TLS, QATENTION_VERIFY_CERT, QATENTION_SWITCH_JAVA, "
        "QATENTION_CLIENT_MODE, QATENTION_CLIENT_PFX, QATENTION_CLIENT_KEY, "
        "QATENTION_CONNECT). Command-line arguments override environment "
        "variables, which override a loaded profile.\n\n"
        "Prefer --password-stdin or saved profiles over --password or "
        "QATENTION_PASSWORD, which may be visible to other processes.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption(QCommandLineOption(
        "smoke-test",
        "Run the non-network UI and TLS smoke test."));
    parser.addOption(QCommandLineOption(
        "profile",
        "Load a saved profile by name.",
        "name"));
    parser.addOption(QCommandLineOption(
        "name",
        "Set the session tab label.",
        "label"));
    parser.addOption(QCommandLineOption(
        "host",
        "BMC hostname or IP address.",
        "host"));
    parser.addOption(QCommandLineOption(
        "user",
        "BMC username or token.",
        "user"));
    parser.addOption(QCommandLineOption(
        "password",
        "BMC password or token (prefer --password-stdin).",
        "password"));
    parser.addOption(QCommandLineOption(
        "password-stdin",
        "Read the BMC password or token from stdin (one line)."));
    parser.addOption(QCommandLineOption(
        "port",
        "Direct KVM console port (default 5900; used with --direct).",
        "port"));
    parser.addOption(QCommandLineOption(
        "web-port",
        "BMC web interface port (default 443, or 80 with --http).",
        "port"));
    parser.addOption(QCommandLineOption(
        "web-login",
        "Log in through the BMC web interface (default)."));
    parser.addOption(QCommandLineOption(
        "direct",
        "Connect directly to the KVM console without web login."));
    parser.addOption(QCommandLineOption(
        "http",
        "Use HTTP instead of HTTPS for BMC web login."));
    parser.addOption(QCommandLineOption(
        "https",
        "Use HTTPS for BMC web login (default)."));
    parser.addOption(QCommandLineOption(
        "tls",
        "Use TLS for direct console and media (default)."));
    parser.addOption(QCommandLineOption(
        "no-tls",
        "Disable TLS for direct console and media."));
    parser.addOption(QCommandLineOption(
        "verify-cert",
        "Require verified BMC TLS certificates."));
    parser.addOption(QCommandLineOption(
        "allow-untrusted",
        "Allow unverified BMC TLS certificates (default)."));
    parser.addOption(QCommandLineOption(
        "switch-java",
        "Switch the BMC console interface to Java."));
    parser.addOption(QCommandLineOption(
        "no-switch-java",
        "Do not switch the BMC console interface to Java (default)."));
    parser.addOption(QCommandLineOption(
        "client-mode",
        "Client certificate mode: auto, current, legacy or custom.",
        "mode"));
    parser.addOption(QCommandLineOption(
        "client-pfx",
        "Path to a custom client certificate/PFX file (implies custom mode).",
        "path"));
    parser.addOption(QCommandLineOption(
        "client-key",
        "Path to a separate PEM private key for --client-pfx.",
        "path"));
    parser.addOption(QCommandLineOption(
        "connect",
        "Connect immediately instead of only pre-filling the dialog."));
}
}   // namespace

LaunchOptions parseLaunchOptions(
    const QStringList& arguments,
    const QProcessEnvironment& environment,
    const aten::Profiles& profiles,
    QIODevice* stdinDevice)
{
    LaunchOptions result;
    QCommandLineParser parser;
    addOptions(parser);
    if (!parser.parse(arguments)) {
        result.error = parser.errorText();
        return result;
    }
    if (parser.isSet("help")) {
        result.exitRequested = true;
        result.exitCode = 0;
        result.message = parser.helpText();
        return result;
    }
    if (parser.isSet("version")) {
        result.exitRequested = true;
        result.exitCode = 0;
        result.message = QCoreApplication::applicationName() + " " +
                         QCoreApplication::applicationVersion() + "\n";
        return result;
    }
    if (!parser.positionalArguments().isEmpty()) {
        result.error =
            "Unexpected argument: " + parser.positionalArguments().first();
        return result;
    }
    if (parser.isSet("smoke-test")) {
        result.smokeTest = true;
        return result;
    }

    auto checkConflict = [&](const char* a, const char* b) -> bool
    {
        if (parser.isSet(a) && parser.isSet(b)) {
            result.error = QString("Use either --%1 or --%2, not both.")
                               .arg(QLatin1String(a), QLatin1String(b));
            return false;
        }
        return true;
    };
    if (!checkConflict("password", "password-stdin") ||
        !checkConflict("web-login", "direct") ||
        !checkConflict("http", "https") || !checkConflict("tls", "no-tls") ||
        !checkConflict("verify-cert", "allow-untrusted") ||
        !checkConflict("switch-java", "no-switch-java"))
    {
        return result;
    }

    // 1. Load saved profile (lowest precedence after defaults).
    QString profileName;
    if (parser.isSet("profile")) {
        profileName = parser.value("profile").trimmed();
        if (profileName.isEmpty()) {
            result.error = "--profile must not be empty.";
            return result;
        }
    } else {
        profileName = envValue(environment, "QATENTION_PROFILE").trimmed();
    }
    if (!profileName.isEmpty()) {
        bool found = false;
        for (const auto& entry: profiles.entries()) {
            const auto map = entry.toMap();
            if (map.value("name").toString() == profileName) {
                result.options = map;
                result.profileName = profileName;
                result.hasOverrides = true;
                found = true;
                break;
            }
        }
        if (!found) {
            result.error = "Unknown profile: " + profileName;
            return result;
        }
    }

    bool webPortSet = result.options.contains("webPort");
    bool portOverride = false;
    bool tlsOverride = false;
    bool webPortOverride = false;
    bool httpOverride = false;
    bool switchJavaOverride = false;

    auto setStringEnv = [&](const QString& envName, const char* key)
    {
        const QString val = envValue(environment, envName);
        if (!val.isEmpty()) {
            result.options[QLatin1String(key)] = val;
            result.hasOverrides = true;
        }
    };
    auto setTrimmedStringEnv = [&](const QString& envName, const char* key)
    {
        const QString val = envValue(environment, envName).trimmed();
        if (!val.isEmpty()) {
            result.options[QLatin1String(key)] = val;
            result.hasOverrides = true;
        }
    };

    // 2. Apply environment variables.
    setTrimmedStringEnv("QATENTION_NAME", "name");
    setTrimmedStringEnv("QATENTION_HOST", "host");
    setStringEnv("QATENTION_USER", "user");
    setStringEnv("QATENTION_PASSWORD", "password");

    if (const QString raw = envValue(environment, "QATENTION_PORT").trimmed();
        !raw.isEmpty())
    {
        const auto port = parsePort(raw, "QATENTION_PORT", result.error);
        if (!port) {
            return result;
        }
        result.options["port"] = *port;
        result.hasOverrides = true;
        portOverride = true;
    }
    if (const QString raw = envValue(environment, "QATENTION_WEB_PORT").trimmed();
        !raw.isEmpty())
    {
        const auto port = parsePort(raw, "QATENTION_WEB_PORT", result.error);
        if (!port) {
            return result;
        }
        result.options["webPort"] = *port;
        result.hasOverrides = true;
        webPortSet = true;
        webPortOverride = true;
    }
    if (const auto val =
            parseBoolEnv(environment, "QATENTION_WEB_LOGIN", result.error))
    {
        result.options["autoArm"] = *val;
        result.hasOverrides = true;
    } else if (!result.error.isEmpty()) {
        return result;
    }
    if (const auto val =
            parseBoolEnv(environment, "QATENTION_HTTP", result.error))
    {
        result.options["http"] = *val;
        result.hasOverrides = true;
        httpOverride = true;
    } else if (!result.error.isEmpty()) {
        return result;
    }
    if (const auto val =
            parseBoolEnv(environment, "QATENTION_TLS", result.error))
    {
        result.options["tls"] = *val;
        result.hasOverrides = true;
        tlsOverride = true;
    } else if (!result.error.isEmpty()) {
        return result;
    }
    if (const auto val =
            parseBoolEnv(environment, "QATENTION_VERIFY_CERT", result.error))
    {
        result.options["allowUntrusted"] = !*val;
        result.hasOverrides = true;
    } else if (!result.error.isEmpty()) {
        return result;
    }
    if (const auto val =
            parseBoolEnv(environment, "QATENTION_SWITCH_JAVA", result.error))
    {
        result.options["switchJava"] = *val;
        result.hasOverrides = true;
        switchJavaOverride = true;
    } else if (!result.error.isEmpty()) {
        return result;
    }

    bool envClientModeExplicit = false;
    QString envClientMode;
    if (const QString raw =
            envValue(environment, "QATENTION_CLIENT_MODE").trimmed().toLower();
        !raw.isEmpty())
    {
        if (!isValidClientMode(raw)) {
            result.error =
                "Invalid QATENTION_CLIENT_MODE: expected auto, current, legacy "
                "or custom.";
            return result;
        }
        envClientModeExplicit = true;
        envClientMode = raw;
        result.options["clientMode"] = raw;
        if (raw != "custom") {
            result.options.remove("clientFile");
            result.options.remove("clientKeyFile");
        }
        result.hasOverrides = true;
    }
    const QString envClientFile =
        envValue(environment, "QATENTION_CLIENT_PFX").trimmed();
    const QString envClientKey =
        envValue(environment, "QATENTION_CLIENT_KEY").trimmed();
    if (!envClientFile.isEmpty() || !envClientKey.isEmpty()) {
        if (envClientModeExplicit && envClientMode != "custom") {
            result.error =
                "QATENTION_CLIENT_PFX/QATENTION_CLIENT_KEY require "
                "QATENTION_CLIENT_MODE=custom.";
            return result;
        }
        result.options["clientMode"] = "custom";
        if (!envClientFile.isEmpty()) {
            result.options["clientFile"] = envClientFile;
        }
        if (!envClientKey.isEmpty()) {
            result.options["clientKeyFile"] = envClientKey;
        }
        result.hasOverrides = true;
    }

    if (const auto val =
            parseBoolEnv(environment, "QATENTION_CONNECT", result.error))
    {
        result.connect = *val;
        if (result.connect) {
            result.hasOverrides = true;
        }
    } else if (!result.error.isEmpty()) {
        return result;
    }

    // 3. Apply command-line arguments (highest precedence).
    auto setTrimmedCli = [&](const char* opt, const char* key) -> bool
    {
        if (!parser.isSet(opt)) {
            return true;
        }
        const QString val = parser.value(opt).trimmed();
        if (val.isEmpty()) {
            result.error = QString("--%1 must not be empty.")
                               .arg(QLatin1String(opt));
            return false;
        }
        result.options[QLatin1String(key)] = val;
        result.hasOverrides = true;
        return true;
    };
    if (!setTrimmedCli("name", "name") || !setTrimmedCli("host", "host")) {
        return result;
    }
    if (parser.isSet("user")) {
        const QString val = parser.value("user");
        if (val.isEmpty()) {
            result.error = "--user must not be empty.";
            return result;
        }
        result.options["user"] = val;
        result.hasOverrides = true;
    }
    if (parser.isSet("password")) {
        const QString val = parser.value("password");
        if (val.isEmpty()) {
            result.error = "--password must not be empty.";
            return result;
        }
        result.options["password"] = val;
        result.hasOverrides = true;
    } else if (parser.isSet("password-stdin")) {
        const QString val = readPasswordStdin(stdinDevice, result.error);
        if (!result.error.isEmpty()) {
            return result;
        }
        result.options["password"] = val;
        result.hasOverrides = true;
    }
    if (parser.isSet("port")) {
        const auto port =
            parsePort(parser.value("port"), "--port", result.error);
        if (!port) {
            return result;
        }
        result.options["port"] = *port;
        result.hasOverrides = true;
        portOverride = true;
    }
    if (parser.isSet("web-port")) {
        const auto port =
            parsePort(parser.value("web-port"), "--web-port", result.error);
        if (!port) {
            return result;
        }
        result.options["webPort"] = *port;
        result.hasOverrides = true;
        webPortSet = true;
        webPortOverride = true;
    }
    if (parser.isSet("web-login")) {
        result.options["autoArm"] = true;
        result.hasOverrides = true;
    } else if (parser.isSet("direct")) {
        result.options["autoArm"] = false;
        result.hasOverrides = true;
    }
    if (parser.isSet("http")) {
        result.options["http"] = true;
        result.hasOverrides = true;
        httpOverride = true;
    } else if (parser.isSet("https")) {
        result.options["http"] = false;
        result.hasOverrides = true;
        httpOverride = true;
    }
    if (parser.isSet("tls")) {
        result.options["tls"] = true;
        result.hasOverrides = true;
        tlsOverride = true;
    } else if (parser.isSet("no-tls")) {
        result.options["tls"] = false;
        result.hasOverrides = true;
        tlsOverride = true;
    }
    if (parser.isSet("verify-cert")) {
        result.options["allowUntrusted"] = false;
        result.hasOverrides = true;
    } else if (parser.isSet("allow-untrusted")) {
        result.options["allowUntrusted"] = true;
        result.hasOverrides = true;
    }
    if (parser.isSet("switch-java")) {
        result.options["switchJava"] = true;
        result.hasOverrides = true;
        switchJavaOverride = true;
    } else if (parser.isSet("no-switch-java")) {
        result.options["switchJava"] = false;
        result.hasOverrides = true;
        switchJavaOverride = true;
    }

    bool cliClientModeExplicit = false;
    QString cliClientMode;
    if (parser.isSet("client-mode")) {
        const QString raw = parser.value("client-mode").trimmed().toLower();
        if (!isValidClientMode(raw)) {
            result.error =
                "Invalid --client-mode: expected auto, current, legacy or "
                "custom.";
            return result;
        }
        cliClientModeExplicit = true;
        cliClientMode = raw;
        result.options["clientMode"] = raw;
        if (raw != "custom") {
            result.options.remove("clientFile");
            result.options.remove("clientKeyFile");
        }
        result.hasOverrides = true;
    }
    if (parser.isSet("client-pfx") || parser.isSet("client-key")) {
        const QString file = parser.value("client-pfx").trimmed();
        const QString key = parser.value("client-key").trimmed();
        if ((parser.isSet("client-pfx") && file.isEmpty()) ||
            (parser.isSet("client-key") && key.isEmpty()))
        {
            result.error = "--client-pfx and --client-key must not be empty.";
            return result;
        }
        if (cliClientModeExplicit && cliClientMode != "custom") {
            result.error =
                "--client-pfx/--client-key require --client-mode custom.";
            return result;
        }
        result.options["clientMode"] = "custom";
        if (parser.isSet("client-pfx")) {
            result.options["clientFile"] = file;
        }
        if (parser.isSet("client-key")) {
            result.options["clientKeyFile"] = key;
        }
        result.hasOverrides = true;
    }
    if (parser.isSet("connect")) {
        result.connect = true;
        result.hasOverrides = true;
    }

    if (result.options.value("http", false).toBool() && !webPortSet) {
        result.options["webPort"] = 80;
    }

    const bool autoArm = result.options.value("autoArm", true).toBool();
    if (autoArm && (portOverride || tlsOverride)) {
        result.warnings.append(
            "--port and --tls/--no-tls apply to direct console connections; "
            "pass --direct to disable web login, or use --web-port for the "
            "BMC web interface.");
    }
    if (!autoArm && (webPortOverride || httpOverride || switchJavaOverride)) {
        result.warnings.append(
            "--web-port, --http and --switch-java apply when logging in "
            "through the BMC web interface.");
    }
    return result;
}
