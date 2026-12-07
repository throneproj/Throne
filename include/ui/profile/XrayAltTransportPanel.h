#pragma once

#include <QJsonObject>
#include <QList>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLineEdit;

// Form for Xray's hysteria (hysteriaSettings) and masque (masqueSettings) transports. Keys the form does not
// know stay in the object untouched, and "Edit as JSON" opens the whole thing.
class XrayAltTransportPanel : public QWidget {
    Q_OBJECT
public:
    explicit XrayAltTransportPanel(QWidget *parent = nullptr);

    void setNetwork(const QString &network);
    void setSettings(const QString &network, const QJsonObject &settings);
    QJsonObject settings(const QString &network) const;

signals:
    void edited();

private:
    struct Field {
        QString network;
        QString path; // dotted, e.g. "masquerade.type"
        QLineEdit *line = nullptr;
        QComboBox *combo = nullptr;
        QCheckBox *check = nullptr;
        QWidget *label = nullptr;
    };
    void add(QFormLayout *form, const QString &network, const QString &path, const QString &label, const QString &tip, const QStringList &items = {}, bool check = false);
    void sync();

    QJsonObject m_hysteria, m_masque;
    QList<Field> m_fields;
    QString m_network;
    bool m_loading = false;
    QWidget *m_hyBody = nullptr, *m_maBody = nullptr;
};
