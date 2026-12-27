#pragma once

#include <QVariantMap>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;

class ClientSelector: public QWidget
{
public:
    explicit ClientSelector(QWidget* parent);
    void load(const QVariantMap& options);
    QVariantMap selection() const;

private:
    QComboBox* mode;
    QWidget* files;
    QLineEdit *certificate, *key, *passphrase;
    QLabel* details;
    QVariantMap paths() const;
    void inspect();
};
