#include "include/ui/profile/XrayAltTransportPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include "include/ui/widget/json/JsonEditorDialog.h"

namespace {
    QJsonValue altGetPath(const QJsonObject &o, const QString &path) {
        const auto parts = path.split('.');
        QJsonValue cur = o;
        for (const auto &p : parts) {
            if (!cur.isObject()) return {};
            cur = cur.toObject().value(p);
        }
        return cur;
    }

    void altSetPath(QJsonObject &o, const QStringList &parts, const QJsonValue &v) {
        if (parts.size() == 1) {
            if (v.isUndefined() || v.isNull()) o.remove(parts[0]);
            else o[parts[0]] = v;
            return;
        }
        auto child = o.value(parts[0]).toObject();
        altSetPath(child, parts.mid(1), v);
        if (child.isEmpty()) o.remove(parts[0]);
        else o[parts[0]] = child;
    }

    QString altText(const QJsonValue &v) {
        if (v.isString()) return v.toString();
        if (v.isDouble()) return QString::number(qint64(v.toDouble()));
        return {};
    }
}

XrayAltTransportPanel::XrayAltTransportPanel(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 4, 0, 0);
    root->setSpacing(6);

    const auto body = [this](QWidget *&w, QFormLayout *&f) {
        w = new QWidget(this);
        f = new QFormLayout(w);
        f->setContentsMargins(0, 0, 0, 0);
        f->setSpacing(6);
        f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    };
    QFormLayout *hf = nullptr, *mf = nullptr;
    body(m_hyBody, hf);
    body(m_maBody, mf);

    const QString hy = QStringLiteral("hysteria"), ma = QStringLiteral("masque");
    add(hf, hy, "auth", tr("Auth"), tr("auth: the password the Hysteria 2 server expects."));
    add(hf, hy, "udpIdleTimeout", tr("UDP idle timeout"), tr("udpIdleTimeout: seconds before an idle UDP session is closed (default 60)."));
    add(hf, hy, "masquerade.type", tr("Masquerade"), tr("masquerade.type: what the server shows to anything that is not Hysteria."), {"", "file", "proxy", "string"});
    add(hf, hy, "masquerade.dir", tr("Masquerade dir"), tr("masquerade.dir: folder served when the type is file."));
    add(hf, hy, "masquerade.url", tr("Masquerade URL"), tr("masquerade.url: site proxied when the type is proxy."));
    add(hf, hy, "masquerade.rewriteHost", tr("Rewrite host"), tr("masquerade.rewriteHost: send the proxied site's own Host header."), {}, true);
    add(hf, hy, "masquerade.insecure", tr("Skip certificate check"), tr("masquerade.insecure: do not verify the proxied site's certificate."), {}, true);
    add(hf, hy, "masquerade.content", tr("Masquerade content"), tr("masquerade.content: body returned when the type is string."));
    add(hf, hy, "masquerade.statusCode", tr("Masquerade status"), tr("masquerade.statusCode: HTTP status returned when the type is string."));

    add(mf, ma, "host", tr("Host"), tr("host: the MASQUE proxy's host name."));
    add(mf, ma, "path", tr("Path"), tr("path: URI template; default /.well-known/masque/ip/{target}/{ipproto}/"));
    add(mf, ma, "user", tr("User"), tr("user: proxy user name."));
    add(mf, ma, "pass", tr("Password"), tr("pass: proxy password."));
    add(mf, ma, "warp", tr("WARP"), tr("warp: connect to Cloudflare WARP's MASQUE endpoint."), {}, true);

    root->addWidget(m_hyBody);
    root->addWidget(m_maBody);

    auto *json = new QPushButton(tr("Edit as JSON…"), this);
    json->setCursor(Qt::PointingHandCursor);
    connect(json, &QPushButton::clicked, this, [this] {
        auto cur = settings(m_network);
        auto *editor = new JsonEdit::JsonEditorDialog(cur, this);
        const auto result = editor->OpenEditor();
        editor->deleteLater();
        setSettings(m_network, result);
        emit edited();
    });
    root->addWidget(json, 0, Qt::AlignLeft);
    setNetwork({});
}

void XrayAltTransportPanel::add(QFormLayout *form, const QString &network, const QString &path, const QString &label, const QString &tip, const QStringList &items, bool check) {
    Field f;
    f.network = network;
    f.path = path;
    QWidget *w = nullptr;
    if (check) {
        f.check = new QCheckBox(label, this);
        connect(f.check, &QCheckBox::toggled, this, &XrayAltTransportPanel::sync);
        w = f.check;
        form->addRow(w);
    } else {
        if (!items.isEmpty()) {
            f.combo = new QComboBox(this);
            f.combo->addItems(items);
            connect(f.combo, &QComboBox::currentTextChanged, this, &XrayAltTransportPanel::sync);
            w = f.combo;
        } else {
            f.line = new QLineEdit(this);
            connect(f.line, &QLineEdit::textEdited, this, &XrayAltTransportPanel::sync);
            w = f.line;
        }
        f.label = new QLabel(label, this);
        form->addRow(f.label, w);
    }
    w->setToolTip(tip);
    if (f.label) f.label->setToolTip(tip);
    m_fields << f;
}

void XrayAltTransportPanel::setNetwork(const QString &network) {
    m_network = network;
    m_hyBody->setVisible(network == QLatin1String("hysteria"));
    m_maBody->setVisible(network == QLatin1String("masque"));
    setVisible(network == QLatin1String("hysteria") || network == QLatin1String("masque"));
}

void XrayAltTransportPanel::setSettings(const QString &network, const QJsonObject &settings) {
    (network == QLatin1String("hysteria") ? m_hysteria : m_masque) = settings;
    m_loading = true;
    for (auto &f : m_fields) {
        if (f.network != network) continue;
        const auto v = altGetPath(settings, f.path);
        if (f.check) {
            f.check->setChecked(v.toBool());
        } else if (f.combo) {
            const auto t = altText(v);
            if (f.combo->findText(t) < 0) f.combo->addItem(t);
            f.combo->setCurrentText(t);
        } else {
            f.line->setText(altText(v));
        }
    }
    m_loading = false;
}

QJsonObject XrayAltTransportPanel::settings(const QString &network) const {
    auto obj = network == QLatin1String("hysteria") ? m_hysteria : m_masque;
    for (const auto &f : m_fields) {
        if (f.network != network) continue;
        QJsonValue v;
        if (f.check) {
            if (f.check->isChecked()) v = true;
        } else {
            const QString t = (f.combo ? f.combo->currentText() : f.line->text()).trimmed();
            if (!t.isEmpty()) {
                bool ok = false;
                const qint64 n = t.toLongLong(&ok);
                v = ok && QString::number(n) == t ? QJsonValue(double(n)) : QJsonValue(t);
            }
        }
        altSetPath(obj, f.path.split('.'), v);
    }
    if (network == QLatin1String("hysteria")) obj["version"] = 2;
    return obj;
}

void XrayAltTransportPanel::sync() {
    if (m_loading) return;
    emit edited();
}
