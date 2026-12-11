#include "include/ui/app/dialog_about.h"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QFrame>
#include <QHash>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMouseEvent>
#include <QProcess>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include "NkrVersion.h"
#include "include/global/Configs.hpp"
#include "include/ui/utils/LucideIcon.h"
#include "include/ui/utils/ShellColors.h"

namespace {
    // A card row: icon, caption, then either a value (selectable, right aligned) or a chevron link.
    class AboutRow : public QWidget {
    public:
        std::function<void()> onClick;

        AboutRow(const QString &icon, const QString &caption, QWidget *parent) : QWidget(parent) {
            const auto sc = ShellColors::from(qApp->palette());
            setMinimumHeight(46);
            auto *h = new QHBoxLayout(this);
            h->setContentsMargins(14, 6, 14, 6);
            h->setSpacing(12);
            if (!icon.isEmpty()) {
                auto *ic = new QLabel(this);
                ic->setPixmap(Lucide::pixmap(icon, sc.accent, 18));
                ic->setFixedWidth(22);
                h->addWidget(ic);
            }
            auto *cap = new QLabel(caption, this);
            h->addWidget(cap, 1);
            m_layout = h;
        }

        QLabel *addValue(const QString &text) {
            auto *v = new QLabel(text, this);
            v->setObjectName(QStringLiteral("cardSubtitle"));
            v->setTextFormat(Qt::PlainText);
            v->setTextInteractionFlags(Qt::TextSelectableByMouse);
            m_layout->addWidget(v);
            return v;
        }

        void makeLink() {
            const auto sc = ShellColors::from(qApp->palette());
            setCursor(Qt::PointingHandCursor);
            auto *chev = new QLabel(this);
            chev->setPixmap(Lucide::pixmap(QStringLiteral("chevron-right"), sc.muted, 16));
            m_layout->addWidget(chev);
            for (auto *child : findChildren<QLabel *>()) child->setAttribute(Qt::WA_TransparentForMouseEvents);
        }

    protected:
        void mouseReleaseEvent(QMouseEvent *e) override {
            if (e->button() == Qt::LeftButton && onClick) onClick();
        }

    private:
        QHBoxLayout *m_layout = nullptr;
    };

    QFrame *card(QWidget *parent) {
        auto *f = new QFrame(parent);
        f->setObjectName(QStringLiteral("settingsCard"));
        auto *l = new QVBoxLayout(f);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(0);
        return f;
    }

    void addSeparator(QFrame *cardFrame) {
        auto *sep = new QFrame;
        sep->setObjectName(QStringLiteral("cardSeparator"));
        sep->setFixedHeight(1);
        auto *wrap = new QHBoxLayout;
        wrap->setContentsMargins(50, 0, 0, 0);
        wrap->addWidget(sep);
        static_cast<QVBoxLayout *>(cardFrame->layout())->addLayout(wrap);
    }

    QLabel *heading(const QString &text, QWidget *parent) {
        auto *l = new QLabel(text.toUpper(), parent);
        l->setObjectName(QStringLiteral("settingsHeading"));
        return l;
    }
}

DialogAbout::DialogAbout(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("About"));
    const auto sc = ShellColors::from(qApp->palette());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    // Hero: logo, name, version and what it is.
    auto *hero = new QVBoxLayout;
    hero->setAlignment(Qt::AlignHCenter);
    hero->setSpacing(6);
    auto *icon = new QLabel(this);
    icon->setPixmap(QIcon(QStringLiteral(":/Throne/Throne.png")).pixmap(72));
    icon->setAlignment(Qt::AlignCenter);
    hero->addWidget(icon);
    auto *title = new QLabel(QStringLiteral("Throne"), this);
    title->setObjectName(QStringLiteral("pageTitle"));
    title->setAlignment(Qt::AlignCenter);
    hero->addWidget(title);
    auto *versionChip = new QLabel(QStringLiteral("v") + QStringLiteral(NKR_VERSION), this);
    versionChip->setObjectName(QStringLiteral("chip"));
    versionChip->setAlignment(Qt::AlignCenter);
    versionChip->setTextInteractionFlags(Qt::TextSelectableByMouse);
    hero->addWidget(versionChip, 0, Qt::AlignHCenter);
    auto *description = new QLabel(tr("Open-source, cross-platform proxy manager, the successor to Nekoray."), this);
    description->setObjectName(QStringLiteral("cardSubtitle"));
    description->setWordWrap(true);
    description->setAlignment(Qt::AlignCenter);
    hero->addWidget(description);
    root->addLayout(hero);
    root->addSpacing(10);

    // Components. The core answers --version a moment after the page opens.
    root->addWidget(heading(tr("Components"), this));
    auto *components = card(this);
    QLabel *singBoxVersion = nullptr, *xrayVersion = nullptr, *goVersion = nullptr;
    const auto addComponent = [&](const QString &icon, const QString &name, const QString &value, QLabel **out, bool last) {
        auto *row = new AboutRow(icon, name, components);
        auto *label = row->addValue(value);
        if (out) *out = label;
        components->layout()->addWidget(row);
        if (!last) addSeparator(components);
    };
    addComponent(QStringLiteral("layers"), QStringLiteral("sing-box"), QStringLiteral("…"), &singBoxVersion, false);
    addComponent(QStringLiteral("zap"), QStringLiteral("Xray-core"), QStringLiteral("…"), &xrayVersion, false);
    addComponent(QStringLiteral("wrench"), QStringLiteral("Go"), QStringLiteral("…"), &goVersion, false);
    addComponent(QStringLiteral("layout-dashboard"), QStringLiteral("Qt"), QString::fromLatin1(qVersion()), nullptr, true);
    root->addWidget(components);
    root->addSpacing(8);

    // Links.
    root->addWidget(heading(tr("Community"), this));
    auto *links = card(this);
    const auto addLink = [&](const QString &icon, const QString &caption, const QString &url, bool last) {
        auto *row = new AboutRow(icon, caption, links);
        row->makeLink();
        row->onClick = [url] { QDesktopServices::openUrl(QUrl(url)); };
        links->layout()->addWidget(row);
        if (!last) addSeparator(links);
    };
    addLink(QStringLiteral("globe"), QStringLiteral("GitHub"), QStringLiteral("https://github.com/throneproj/Throne"), false);
    addLink(QStringLiteral("rss"), QStringLiteral("Telegram"), QStringLiteral("https://t.me/ThroneProj"), false);
    addLink(QStringLiteral("zap"), tr("Support Throne"),
            QStringLiteral("https://github.com/throneproj/Throne/blob/dev/.github/donate/Donate.md"), true);
    root->addWidget(links);
    root->addSpacing(8);

    // One-tap copy of the versions, for bug reports.
    auto *copyCard = card(this);
    auto *copyRow = new AboutRow(QStringLiteral("copy"), tr("Copy version info"), copyCard);
    copyRow->makeLink();
    copyRow->onClick = [=] {
        QApplication::clipboard()->setText(QStringLiteral("Throne %1\nsing-box %2\nXray-core %3\nGo %4\nQt %5")
                                               .arg(QStringLiteral(NKR_VERSION), singBoxVersion->text(), xrayVersion->text(), goVersion->text(),
                                                    QString::fromLatin1(qVersion())));
    };
    copyCard->layout()->addWidget(copyRow);
    root->addWidget(copyCard);
    root->addStretch(1);
    Q_UNUSED(sc)

    // A core predating --version still prints its sing-box and Xray lines before failing for want of a GUI socket.
    auto *core = new QProcess(this);
    core->setStandardInputFile(QProcess::nullDevice());
    const auto showCoreVersions = [=, this](const QByteArray &output) {
        QHash<QString, QString> found;
        for (const auto &line : QString::fromUtf8(output).split(QLatin1Char('\n'))) {
            const auto colon = line.indexOf(QLatin1String(": "));
            if (colon > 0) found.insert(line.left(colon), line.mid(colon + 2).trimmed());
        }
        const auto unknown = tr("Unknown");
        singBoxVersion->setText(found.value(QStringLiteral("sing-box"), unknown));
        xrayVersion->setText(found.value(QStringLiteral("Xray-core"), unknown));
        goVersion->setText(found.value(QStringLiteral("Go"), unknown));
    };
    connect(core, &QProcess::finished, this, [=] { showCoreVersions(core->readAllStandardOutput()); });
    connect(core, &QProcess::errorOccurred, this, [=](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) showCoreVersions({});
    });
    QTimer::singleShot(3000, core, [core] { core->kill(); });
    core->start(Configs::FindCoreRealPath(), {QStringLiteral("--version")});
}
