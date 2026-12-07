#include "include/ui/profile/XhttpExtraPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include "include/configs/common/xrayStreamSetting.h"

namespace {
    QString asText(const QJsonValue &v) {
        if (v.isString()) return v.toString();
        if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        if (v.isDouble()) {
            const double d = v.toDouble();
            return d == qint64(d) ? QString::number(qint64(d)) : QString::number(d);
        }
        return {};
    }

    // Numbers stay numbers, ranges ("100-1000") and words stay strings.
    QJsonValue fromText(const QString &text) {
        bool ok = false;
        const qint64 n = text.toLongLong(&ok);
        if (ok && QString::number(n) == text) return double(n);
        return text;
    }

    void put(QJsonObject &obj, const QString &key, const QString &text) {
        const QString t = text.trimmed();
        if (t.isEmpty()) obj.remove(key);
        else obj[key] = fromText(t);
    }
}

XhttpExtraPanel::XhttpExtraPanel(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 6, 0, 0);
    root->setSpacing(6);

    const auto newBody = [this](QFormLayout *&form) {
        auto *w = new QWidget(this);
        form = new QFormLayout(w);
        form->setContentsMargins(8, 4, 0, 4);
        form->setSpacing(6);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        return w;
    };

    QFormLayout *f = nullptr;
    auto *pad = newBody(f);
    addText(f, {}, "xPaddingBytes", tr("Padding bytes"), tr("xPaddingBytes: random padding size added to requests, e.g. 100-1000."), "100-1000");
    addCheck(f, {}, "xPaddingObfsMode", tr("Obfuscated padding"), tr("xPaddingObfsMode: hide the padding in a custom key/header/placement."));
    addText(f, {}, "xPaddingKey", tr("Padding key"), tr("xPaddingKey: name of the padding parameter."));
    addText(f, {}, "xPaddingHeader", tr("Padding header"), tr("xPaddingHeader: header carrying the padding."));
    addCombo(f, {}, "xPaddingPlacement", tr("Padding placement"), tr("xPaddingPlacement: where the padding goes."),
             {"", "queryInHeader", "header", "cookie", "query"});
    addCombo(f, {}, "xPaddingMethod", tr("Padding method"), tr("xPaddingMethod: how the padding is built."), {"", "repeat-x", "tokenish"});
    root->addWidget(section(tr("Padding"), pad, false));

    auto *up = newBody(f);
    addCombo(f, {}, "uplinkHTTPMethod", tr("Upload method"), tr("uplinkHTTPMethod: HTTP method for upload requests."), Configs::XrayXHTTPUplinkMethods);
    addCombo(f, {}, "uplinkDataPlacement", tr("Upload data placement"), tr("uplinkDataPlacement: where upload data travels (packet-up)."),
             Configs::XrayXHTTPUplinkDataPlacements);
    addText(f, {}, "uplinkDataKey", tr("Upload data key"), tr("uplinkDataKey: name used when the data is in a header or cookie."));
    addText(f, {}, "uplinkChunkSize", tr("Upload chunk size"), tr("uplinkChunkSize: size of each upload chunk when data is not in the body."));
    addText(f, {}, "scMaxEachPostBytes", tr("Max bytes per POST"), tr("scMaxEachPostBytes: upper bound of one upload request (packet-up)."), "1000000");
    addText(f, {}, "scMinPostsIntervalMs", tr("Min POST interval (ms)"), tr("scMinPostsIntervalMs: minimum gap between upload requests."), "30");
    addText(f, {}, "scStreamUpServerSecs", tr("Stream-up keep-alive (s)"), tr("scStreamUpServerSecs: server keep-alive for stream-up, e.g. 20-80."), "20-80");
    addCheck(f, {}, "noGRPCHeader", tr("No gRPC header"), tr("noGRPCHeader: do not send the gRPC content type (stream-up/one)."));
    addCheck(f, {}, "noSSEHeader", tr("No SSE header"), tr("noSSEHeader: do not send the event-stream content type on download."));
    root->addWidget(section(tr("Upload"), up, false));

    auto *ses = newBody(f);
    addCombo(f, {}, "sessionIDPlacement", tr("Session ID placement"), tr("sessionIDPlacement: where the session id is sent."), Configs::XrayXHTTPMetaPlacements);
    addText(f, {}, "sessionIDKey", tr("Session ID key"), tr("sessionIDKey: parameter/header name of the session id."));
    addText(f, {}, "sessionIDLength", tr("Session ID length"), tr("sessionIDLength: length of generated session ids."));
    addCombo(f, {}, "seqPlacement", tr("Sequence placement"), tr("seqPlacement: where the sequence number is sent."), Configs::XrayXHTTPMetaPlacements);
    addText(f, {}, "seqKey", tr("Sequence key"), tr("seqKey: parameter/header name of the sequence number."));
    root->addWidget(section(tr("Session"), ses, false));

    auto *mux = newBody(f);
    addText(f, "xmux", "maxConcurrency", tr("Max concurrency"), tr("xmux.maxConcurrency: streams per connection, e.g. 16-32."), "16-32");
    addText(f, "xmux", "maxConnections", tr("Max connections"), tr("xmux.maxConnections: parallel connections; conflicts with maxConcurrency."));
    addText(f, "xmux", "cMaxReuseTimes", tr("Reuse times"), tr("xmux.cMaxReuseTimes: how often a connection is reused."));
    addText(f, "xmux", "hMaxRequestTimes", tr("Max requests"), tr("xmux.hMaxRequestTimes: requests per connection, e.g. 600-900."), "600-900");
    addText(f, "xmux", "hMaxReusableSecs", tr("Reusable seconds"), tr("xmux.hMaxReusableSecs: lifetime of a reusable connection."), "1800-3000");
    addText(f, "xmux", "hKeepAlivePeriod", tr("Keep-alive period (s)"), tr("xmux.hKeepAlivePeriod: HTTP/2 ping period."));
    root->addWidget(section(tr("Multiplexing (xmux)"), mux, false));

    // Download path.
    auto *dl = newBody(f);
    m_dlEnabled = new QCheckBox(tr("Download through a separate server or path"), dl);
    m_dlEnabled->setToolTip(tr("downloadSettings: split upload and download onto different addresses (needs a non stream-one mode)."));
    f->addRow(m_dlEnabled);
    m_dlBody = new QWidget(dl);
    auto *df = new QFormLayout(m_dlBody);
    df->setContentsMargins(0, 0, 0, 0);
    df->setSpacing(6);
    df->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_dlAddress = new QLineEdit(m_dlBody);
    m_dlPort = new QLineEdit(m_dlBody);
    m_dlSecurity = new QComboBox(m_dlBody);
    m_dlSecurity->addItems({"tls", "reality", "none"});
    m_dlSni = new QLineEdit(m_dlBody);
    m_dlAlpn = new QLineEdit(m_dlBody);
    m_dlAlpn->setPlaceholderText("h2,http/1.1");
    m_dlFingerprint = new QComboBox(m_dlBody);
    m_dlFingerprint->setEditable(true);
    m_dlFingerprint->addItems({"", "chrome", "firefox", "safari", "ios", "android", "edge", "360", "qq", "random", "randomized"});
    m_dlHost = new QLineEdit(m_dlBody);
    m_dlPath = new QLineEdit(m_dlBody);
    m_dlMode = new QComboBox(m_dlBody);
    m_dlMode->addItems(Configs::XrayXHTTPModes);
    df->addRow(tr("Address"), m_dlAddress);
    df->addRow(tr("Port"), m_dlPort);
    df->addRow(tr("Security"), m_dlSecurity);
    df->addRow(tr("SNI"), m_dlSni);
    df->addRow(tr("ALPN"), m_dlAlpn);
    df->addRow(tr("Fingerprint"), m_dlFingerprint);
    m_dlRealityRows = new QWidget(m_dlBody);
    auto *rf = new QFormLayout(m_dlRealityRows);
    rf->setContentsMargins(0, 0, 0, 0);
    rf->setSpacing(6);
    m_dlPbk = new QLineEdit(m_dlRealityRows);
    m_dlSid = new QLineEdit(m_dlRealityRows);
    m_dlSpx = new QLineEdit(m_dlRealityRows);
    rf->addRow(tr("Public key"), m_dlPbk);
    rf->addRow(tr("Short ID"), m_dlSid);
    rf->addRow(tr("SpiderX"), m_dlSpx);
    df->addRow(m_dlRealityRows);
    df->addRow(tr("Host"), m_dlHost);
    df->addRow(tr("Path"), m_dlPath);
    df->addRow(tr("Mode"), m_dlMode);
    f->addRow(m_dlBody);
    m_downloadSection = section(tr("Download"), dl, false);
    root->addWidget(m_downloadSection);

    const auto syncDownload = [this] {
        m_dlBody->setVisible(m_dlEnabled->isChecked());
        m_dlRealityRows->setVisible(m_dlSecurity->currentText() == "reality");
    };
    connect(m_dlEnabled, &QCheckBox::toggled, this, [this, syncDownload] { syncDownload(); if (!m_loading) emit edited(); });
    connect(m_dlSecurity, &QComboBox::currentTextChanged, this, [this, syncDownload] { syncDownload(); if (!m_loading) emit edited(); });
    for (auto *e : {m_dlAddress, m_dlPort, m_dlSni, m_dlAlpn, m_dlHost, m_dlPath, m_dlPbk, m_dlSid, m_dlSpx}) {
        connect(e, &QLineEdit::textEdited, this, [this] { if (!m_loading) emit edited(); });
    }
    connect(m_dlFingerprint, &QComboBox::currentTextChanged, this, [this] { if (!m_loading) emit edited(); });
    connect(m_dlMode, &QComboBox::currentTextChanged, this, [this] { if (!m_loading) emit edited(); });
    syncDownload();

    auto *json = new QPushButton(tr("Edit as JSON…"), this);
    json->setToolTip(tr("Edit the whole extra object by hand; unknown keys are kept either way."));
    m_jsonButton = json;
    root->addWidget(json, 0, Qt::AlignLeft);
}

QWidget *XhttpExtraPanel::section(const QString &title, QWidget *body, bool open) {
    auto *box = new QWidget(this);
    auto *l = new QVBoxLayout(box);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(2);
    auto *head = new QToolButton(box);
    head->setText(title);
    head->setCheckable(true);
    head->setChecked(open);
    head->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    head->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    head->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    head->setStyleSheet(QStringLiteral("QToolButton{text-align:left;font-weight:600;padding:4px 2px;}"));
    body->setVisible(open);
    connect(head, &QToolButton::toggled, body, [head, body](bool on) {
        body->setVisible(on);
        head->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });
    l->addWidget(head);
    l->addWidget(body);
    box->setProperty("sectionHead", QVariant::fromValue<QObject *>(head));
    return box;
}

void XhttpExtraPanel::addText(QFormLayout *form, const QString &group, const QString &key, const QString &label, const QString &tip, const QString &placeholder) {
    auto *e = new QLineEdit(form->parentWidget());
    e->setToolTip(tip);
    e->setPlaceholderText(placeholder);
    auto *l = new QLabel(label, form->parentWidget());
    l->setToolTip(tip);
    form->addRow(l, e);
    connect(e, &QLineEdit::textEdited, this, [this] { if (!m_loading) emit edited(); });
    Field fld;
    fld.key = key;
    fld.group = group;
    fld.line = e;
    m_fields << fld;
}

void XhttpExtraPanel::addCombo(QFormLayout *form, const QString &group, const QString &key, const QString &label, const QString &tip, const QStringList &items) {
    auto *c = new QComboBox(form->parentWidget());
    c->setEditable(true);
    c->addItems(items);
    c->setToolTip(tip);
    auto *l = new QLabel(label, form->parentWidget());
    l->setToolTip(tip);
    form->addRow(l, c);
    connect(c, &QComboBox::currentTextChanged, this, [this] { if (!m_loading) emit edited(); });
    Field fld;
    fld.key = key;
    fld.group = group;
    fld.combo = c;
    m_fields << fld;
}

void XhttpExtraPanel::addCheck(QFormLayout *form, const QString &group, const QString &key, const QString &label, const QString &tip) {
    auto *c = new QCheckBox(label, form->parentWidget());
    c->setToolTip(tip);
    form->addRow(c);
    connect(c, &QCheckBox::toggled, this, [this] { if (!m_loading) emit edited(); });
    Field fld;
    fld.key = key;
    fld.group = group;
    fld.check = c;
    m_fields << fld;
}

void XhttpExtraPanel::setDownloadAllowed(bool allowed) {
    if (m_downloadSection != nullptr) m_downloadSection->setVisible(allowed);
}

void XhttpExtraPanel::fillDownload(const QJsonObject &ds) {
    const bool on = !ds.isEmpty();
    m_dlEnabled->setChecked(on);
    m_dlAddress->setText(asText(ds.value("address")));
    m_dlPort->setText(asText(ds.value("port")));
    const QString security = ds.value("security").toString(on ? "none" : "tls");
    m_dlSecurity->setCurrentText(security.isEmpty() ? "none" : security);
    const auto tls = ds.value("tlsSettings").toObject();
    const auto reality = ds.value("realitySettings").toObject();
    const auto &sec = security == "reality" ? reality : tls;
    m_dlSni->setText(sec.value("serverName").toString());
    QStringList alpn;
    for (const auto &v : tls.value("alpn").toArray()) alpn << v.toString();
    m_dlAlpn->setText(alpn.join(','));
    m_dlFingerprint->setCurrentText(sec.value("fingerprint").toString());
    m_dlPbk->setText(reality.value("publicKey").toString());
    m_dlSid->setText(reality.value("shortId").toString());
    m_dlSpx->setText(reality.value("spiderX").toString());
    const auto xs = ds.value("xhttpSettings").toObject();
    m_dlHost->setText(xs.value("host").toString());
    m_dlPath->setText(xs.value("path").toString());
    m_dlMode->setCurrentText(xs.value("mode").toString("auto"));
    m_dlBody->setVisible(on);
    m_dlRealityRows->setVisible(security == "reality");
    if (on) {
        if (auto *head = qobject_cast<QToolButton *>(m_downloadSection->property("sectionHead").value<QObject *>())) head->setChecked(true);
    }
}

QJsonObject XhttpExtraPanel::downloadObject() const {
    if (!m_dlEnabled->isChecked()) return {};
    QJsonObject ds = m_base.value("downloadSettings").toObject();
    ds["network"] = "xhttp";
    put(ds, "address", m_dlAddress->text());
    put(ds, "port", m_dlPort->text());
    const QString security = m_dlSecurity->currentText();
    ds["security"] = security;

    QJsonObject tls = ds.value("tlsSettings").toObject();
    QJsonObject reality = ds.value("realitySettings").toObject();
    QJsonObject &sec = security == "reality" ? reality : tls;
    put(sec, "serverName", m_dlSni->text());
    put(sec, "fingerprint", m_dlFingerprint->currentText());
    if (security == "tls") {
        QJsonArray alpn;
        for (const auto &p : m_dlAlpn->text().split(',', Qt::SkipEmptyParts)) alpn << p.trimmed();
        if (alpn.isEmpty()) tls.remove("alpn");
        else tls["alpn"] = alpn;
    }
    if (security == "reality") {
        put(reality, "publicKey", m_dlPbk->text());
        put(reality, "shortId", m_dlSid->text());
        put(reality, "spiderX", m_dlSpx->text());
    }
    if (security == "tls" && !tls.isEmpty()) ds["tlsSettings"] = tls;
    else if (security != "tls") ds.remove("tlsSettings");
    if (security == "reality" && !reality.isEmpty()) ds["realitySettings"] = reality;
    else if (security != "reality") ds.remove("realitySettings");

    QJsonObject xs = ds.value("xhttpSettings").toObject();
    put(xs, "host", m_dlHost->text());
    put(xs, "path", m_dlPath->text());
    xs["mode"] = m_dlMode->currentText();
    ds["xhttpSettings"] = xs;
    return ds;
}

void XhttpExtraPanel::setExtra(const QJsonObject &extra) {
    m_loading = true;
    m_base = extra;
    const auto xmux = extra.value("xmux").toObject();
    for (const auto &f : std::as_const(m_fields)) {
        const QJsonValue v = f.group == "xmux" ? xmux.value(f.key) : extra.value(f.key);
        if (f.line != nullptr) f.line->setText(asText(v));
        else if (f.combo != nullptr) f.combo->setCurrentText(asText(v));
        else if (f.check != nullptr) f.check->setChecked(v.toBool(false));
    }
    fillDownload(extra.value("downloadSettings").toObject());
    // Open the groups that already hold something.
    for (auto *section : findChildren<QToolButton *>()) {
        Q_UNUSED(section)
    }
    m_loading = false;
}

QJsonObject XhttpExtraPanel::extra() const {
    QJsonObject out = m_base;
    QJsonObject xmux = out.value("xmux").toObject();
    for (const auto &f : m_fields) {
        QJsonObject &target = f.group == "xmux" ? xmux : out;
        if (f.line != nullptr) put(target, f.key, f.line->text());
        else if (f.combo != nullptr) put(target, f.key, f.combo->currentText());
        else if (f.check != nullptr) {
            if (f.check->isChecked()) target[f.key] = true;
            else target.remove(f.key);
        }
    }
    if (xmux.isEmpty()) out.remove("xmux");
    else out["xmux"] = xmux;
    const auto ds = downloadObject();
    if (ds.isEmpty()) out.remove("downloadSettings");
    else out["downloadSettings"] = ds;
    return out;
}
