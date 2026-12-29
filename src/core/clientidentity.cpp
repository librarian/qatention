#include "clientidentity.h"

#include "protocol.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QFile>
#include <QSslSocket>

namespace aten {
static QByteArray readIdentityFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        throw Error(
            ("Cannot open client identity file: " + path).toStdString());
    }
    constexpr qsizetype maxBytes = 1024LL * 1024;
    const auto data = file.read(maxBytes + 1);
    if (data.isEmpty() || !file.atEnd() || data.size() > maxBytes) {
        throw Error("Client identity file must be nonempty and at most 1 MiB");
    }
    return data;
}

ClientIdentity loadClientIdentity(
    const QVariantMap& options,
    const QByteArray& passphrase)
{
    ClientIdentity result;
    const auto mode = options.value("clientMode", "auto").toString();
    QString path, keyPath;
    if (mode == "custom") {
        path = options.value("clientFile").toString();
        keyPath = options.value("clientKeyFile").toString();
        if (path.isEmpty()) {
            throw Error("Choose a client certificate file");
        }
    } else if (mode == "auto") {
        const auto adjacent = qEnvironmentVariable(
                                  "QATENTION_PORTABLE_DIR",
                                  QCoreApplication::applicationDirPath()) +
                              "/client.pfx";
        if (QFile::exists(adjacent)) {
            path = adjacent;
        } else {
            result.allowLegacyRetry = true;
        }
    } else if (mode != "current" && mode != "legacy") {
        throw Error("Unknown client certificate selection");
    }
    if (path.isEmpty()) {
        result.legacy = mode == "legacy";
        const QString prefix =
            result.legacy ? ":/resources/client-2016-" : ":/resources/client-";
        path = prefix + "cert.pem";
        keyPath = prefix + "key.pem";
    }
    const auto data = readIdentityFile(path);
    if (data.contains("-----BEGIN CERTIFICATE-----")) {
        result.chain = QSslCertificate::fromData(data);
        if (!result.chain.isEmpty()) {
            result.certificate = result.chain.takeFirst();
        }
        const auto keyData =
            keyPath.isEmpty() ? data : readIdentityFile(keyPath);
        for (auto algorithm: {QSsl::Rsa, QSsl::Ec, QSsl::Dsa}) {
            result.key = QSslKey(
                keyData,
                algorithm,
                QSsl::Pem,
                QSsl::PrivateKey,
                passphrase);
            if (!result.key.isNull()) {
                break;
            }
        }
        if (result.key.isNull() || result.certificate.isNull()) {
            throw Error(
                "Cannot load PEM client certificate or private key. Check the "
                "key file and passphrase.");
        }
    } else {
        QBuffer buffer;
        buffer.setData(data);
        buffer.open(QIODevice::ReadOnly);
        if (!QSslCertificate::importPkcs12(
                &buffer,
                &result.key,
                &result.certificate,
                &result.chain,
                passphrase) ||
            result.key.isNull() || result.certificate.isNull())
        {
            throw Error(("Cannot import client PFX/P12 with TLS backend " +
                         QSslSocket::activeBackend() +
                         ". Check the file and passphrase or use PEM.")
                            .toStdString());
        }
    }
    return result;
}

void configureClientTls(QSslSocket* socket, const ClientIdentity& identity)
{
    QList<QSslCertificate> chain{identity.certificate};
    chain.append(identity.chain);
    socket->setLocalCertificateChain(chain);
    socket->setPrivateKey(identity.key);
    socket->setProtocol(QSsl::TlsV1_2);
}
}   // namespace aten
