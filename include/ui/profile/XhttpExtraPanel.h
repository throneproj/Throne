#pragma once

#include <QJsonObject>
#include <QList>
#include <QWidget>

class QAbstractButton;
class QCheckBox;
class QComboBox;
class QLineEdit;

// The XHTTP "extra" object as a form: padding, upload tuning, session/seq placement, xmux and the separate
// download path (downloadSettings). Keys the form does not know are kept untouched in the object.
class XhttpExtraPanel : public QWidget {
    Q_OBJECT
public:
    explicit XhttpExtraPanel(QWidget *parent = nullptr);

    // Fills the form from an extra object (also remembers it as the base for unknown keys).
    void setExtra(const QJsonObject &extra);
    // The base object with every form value merged in.
    QJsonObject extra() const;
    // downloadSettings is refused by Xray in stream-one mode.
    void setDownloadAllowed(bool allowed);
    QAbstractButton *jsonButton() const { return m_jsonButton; }

signals:
    void edited();

private:
    struct Field {
        QString key;
        QString group; // "", "xmux"
        QLineEdit *line = nullptr;
        QComboBox *combo = nullptr;
        QCheckBox *check = nullptr;
    };

    // A collapsed, titled section (click the title to open it).
    QWidget *section(const QString &title, QWidget *body);
    void markEdited() { if (!m_loading) emit edited(); }
    void addText(class QFormLayout *form, const QString &group, const QString &key, const QString &label, const QString &tip, const QString &placeholder = {});
    void addCombo(class QFormLayout *form, const QString &group, const QString &key, const QString &label, const QString &tip, const QStringList &items);
    void addCheck(class QFormLayout *form, const QString &group, const QString &key, const QString &label, const QString &tip);
    QJsonObject downloadObject() const;
    void fillDownload(const QJsonObject &ds);

    QJsonObject m_base;
    QList<Field> m_fields;
    bool m_loading = false;
    QAbstractButton *m_jsonButton = nullptr;

    QWidget *m_downloadSection = nullptr;
    QCheckBox *m_dlEnabled = nullptr;
    QWidget *m_dlBody = nullptr;
    QLineEdit *m_dlAddress = nullptr, *m_dlPort = nullptr, *m_dlSni = nullptr, *m_dlAlpn = nullptr, *m_dlHost = nullptr, *m_dlPath = nullptr;
    QLineEdit *m_dlPbk = nullptr, *m_dlSid = nullptr, *m_dlSpx = nullptr;
    QComboBox *m_dlSecurity = nullptr, *m_dlFingerprint = nullptr, *m_dlMode = nullptr;
    QWidget *m_dlRealityRows = nullptr;
};
