#pragma once

#include <QSslCertificate>
#include <QSslKey>
#include <QVariantMap>

class QSslSocket;

namespace aten {
struct ClientIdentity
{
    QSslCertificate certificate = QSslCertificate();
    QSslKey key;
    QList<QSslCertificate> chain;
    bool allowLegacyRetry = false;
    bool legacy = false;

    bool operator==(const ClientIdentity& other) const
    {
        return certificate == other.certificate && key == other.key &&
               chain == other.chain &&
               allowLegacyRetry == other.allowLegacyRetry &&
               legacy == other.legacy;
    }
};

ClientIdentity loadClientIdentity(
    const QVariantMap& options = {},
    const QByteArray& passphrase = {});
void configureClientTls(
    QSslSocket* socket,
    const ClientIdentity& identity = loadClientIdentity());
}   // namespace aten
Q_DECLARE_METATYPE(aten::ClientIdentity)
