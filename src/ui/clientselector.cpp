#include "clientselector.h"

#include "core/clientidentity.h"

#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

ClientSelector::ClientSelector(QWidget* parent)
    : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mode = new QComboBox(this);
    mode->setObjectName("clientMode");
    mode->addItem("Automatic", "auto");
    mode->addItem("Supermicro 2026–2041", "current");
    mode->addItem("Supermicro 2016–2026 (expired)", "legacy");
    mode->addItem("Custom file…", "custom");
    layout->addWidget(mode);
    files = new QWidget(this);
    auto* form = new QFormLayout(files);
    form->setContentsMargins(0, 0, 0, 0);
    auto addFile = [&](const QString& label, const QString& filter)
    {
        auto* row = new QHBoxLayout;
        auto* edit = new QLineEdit(files);
        auto* browse = new QPushButton("Browse…", files);
        row->addWidget(edit);
        row->addWidget(browse);
        form->addRow(label, row);
        connect(
            browse,
            &QPushButton::clicked,
            this,
            [this, edit, label, filter]
            {
                auto path = QFileDialog::getOpenFileName(
                    this,
                    label,
                    edit->text(),
                    filter);
                if (!path.isEmpty()) {
                    edit->setText(path);
                }
            });
        return edit;
    };
    certificate = addFile(
        "Certificate",
        "Certificates (*.pfx *.p12 *.pem *.crt);;All files (*)");
    certificate->setObjectName("clientFile");
    key = addFile("PEM key", "Private keys (*.pem *.key);;All files (*)");
    key->setObjectName("clientKeyFile");
    key->setPlaceholderText("Only for a separate key");
    passphrase = new QLineEdit(files);
    passphrase->setObjectName("clientPassphrase");
    passphrase->setEchoMode(QLineEdit::Password);
    passphrase->setPlaceholderText("Optional, never saved");
    form->addRow("Passphrase", passphrase);
    auto* preview = new QPushButton("Inspect certificate", files);
    form->addRow(preview);
    layout->addWidget(files);
    details = new QLabel(this);
    details->setObjectName("clientDetails");
    details->setTextFormat(Qt::PlainText);
    details->setWordWrap(true);
    layout->addWidget(details);
    connect(preview, &QPushButton::clicked, this, &ClientSelector::inspect);
    for (auto* edit: {certificate, key, passphrase}) {
        connect(edit, &QLineEdit::textChanged, details, &QLabel::clear);
    }
    connect(
        mode,
        &QComboBox::currentIndexChanged,
        this,
        [this]
        {
            const bool custom = mode->currentData() == "custom";
            files->setVisible(custom);
            details->clear();
            if (!custom) {
                passphrase->clear();
                inspect();
            }
        });
    load({});
}

void ClientSelector::load(const QVariantMap& options)
{
    passphrase->clear();
    certificate->setText(options.value("clientFile").toString());
    key->setText(options.value("clientKeyFile").toString());
    mode->setCurrentIndex(mode->findData(options.value("clientMode", "auto")));
    const bool custom = mode->currentData() == "custom";
    files->setVisible(custom);
    details->clear();
    if (!custom) {
        inspect();
    }
}

QVariantMap ClientSelector::paths() const
{
    QVariantMap options{{"clientMode", mode->currentData()}};
    if (mode->currentData() == "custom") {
        options["clientFile"] = certificate->text();
        options["clientKeyFile"] = key->text();
    }
    return options;
}

QVariantMap ClientSelector::selection() const
{
    auto options = paths();
    if (mode->currentData() == "custom") {
        options["clientIdentity"] = QVariant::fromValue(
            aten::loadClientIdentity(options, passphrase->text().toUtf8()));
    }
    return options;
}

void ClientSelector::inspect()
{
    try {
        const auto identity =
            aten::loadClientIdentity(paths(), passphrase->text().toUtf8());
        const auto& cert = identity.certificate;
        QString info;
        if (mode->currentData() == "auto") {
            info = identity.allowLegacyRetry
                       ? "Current, then legacy on CA rejection.\n"
                       : "Using client.pfx beside the application.\n";
        }
        details->setText(
            info +
            QString("Subject: %1\nIssuer: %2\nValid %3 to %4 (UTC)")
                .arg(
                    cert.subjectDisplayName(),
                    cert.issuerDisplayName(),
                    cert.effectiveDate().toUTC().date().toString(Qt::ISODate),
                    cert.expiryDate().toUTC().date().toString(Qt::ISODate)));
    } catch (const std::exception& e) {
        details->setText(QString::fromUtf8(e.what()));
    }
}
