#include "include/ui/group/dialog_edit_group_advanced.h"

#include "include/configs/sub/GroupUpdater.hpp"
#include "include/configs/sub/SubscriptionFilter.hpp"
#include "include/database/DatabaseManager.h"
#include "include/database/SettingsRepo.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/global/CountryHelper.hpp"
#include "include/ui/utils/ValidationForm.h"

#include <QGuiApplication>
#include <QMenu>
#include <QMouseEvent>
#include <QScreen>
#include <QScrollBar>
#include <QSslSocket>
#include <QStandardItemModel>
#include <QStyle>

namespace {
    // Index 0 of an override combo is Keep Default; the enum values follow.
    template <typename E>
    int overrideIndex(const std::optional<E> &value) {
        return value ? static_cast<int>(*value) + 1 : 0;
    }

    template <typename E>
    std::optional<E> overrideAt(int index) {
        if (index <= 0) return std::nullopt;
        return static_cast<E>(index - 1);
    }

    // GroupUpdater sends only values below 1000 characters without line breaks, and silently falls back otherwise.
    QString groupAdvancedHeaderValueError(const QString &text) {
        if (text.size() < 1000 && !text.contains(QLatin1Char('\n')) && !text.contains(QLatin1Char('\r'))) return {};
        return DialogEditGroupAdvanced::tr("Must be shorter than 1000 characters, on a single line.");
    }

    constexpr int groupAdvancedTypesTextWidth = 260;

    // QMenu closes on every click; this toggles a checkable item in place, so several can be ticked in one visit.
    class GroupAdvancedStayOpenFilter final : public QObject {
    public:
        using QObject::QObject;

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override {
            if (event->type() != QEvent::MouseButtonRelease) return false;
            auto *menu = qobject_cast<QMenu *>(watched);
            if (menu == nullptr) return false;
            QAction *action = menu->actionAt(static_cast<QMouseEvent *>(event)->position().toPoint());
            if (action == nullptr || !action->isCheckable() || !action->isEnabled()) return false;
            action->trigger();
            return true;
        }
    };
}

DialogEditGroupAdvanced::DialogEditGroupAdvanced(const Configs::SubscriptionOptions &options, int serverIntervalHours, int profileCount,
                                                 QWidget *parent)
    : QDialog(parent), ui(new Ui::DialogEditGroupAdvanced), options(options), profileCount(profileCount) {
    ui->setupUi(this);
    form = new Validation::Form(this);
    form->attachStatus(ui->buttonBox);

    const auto &settings = Configs::dataManager->settingsRepo;
    ui->update_interval->setSuffix(tr(" min"));
    ui->update_interval->setSpecialValueText(
        tr("Keep default (%1)").arg(settings->sub_auto_update >= 30 ? tr("%1 min").arg(settings->sub_auto_update) : tr("Off")));
    ui->update_interval->setValue(options.update_interval);
    ui->server_interval->setItemText(0, tr("Keep default (%1)").arg(ui->server_interval->itemText(settings->sub_respect_server_interval ? 1 : 2)));
    ui->server_interval->setCurrentIndex(options.respect_server_interval ? (*options.respect_server_interval ? 1 : 2) : 0);
    if (serverIntervalHours > 0) {
        const auto tip = tr("Use the update interval the subscription server sends (now %1 h).").arg(serverIntervalHours);
        ui->server_interval_l->setToolTip(tip);
        ui->server_interval->setToolTip(tip);
    }

    const auto defaults = Subscription::ResolveIdentity(nullptr);
    globalSendHwid = defaults.sendHwid;
    ui->send_hwid->setItemText(static_cast<int>(Configs::sendHwid::keepDefault),
                               tr("Keep default (%1)").arg(globalSendHwid ? tr("On") : tr("Off")));
    ui->tls_version->setItemText(0, tr("Keep default (%1)").arg(ui->tls_version->itemText(overrideIndex(std::optional(defaults.tlsVersion)))));
    ui->http_version->setItemText(0, tr("Keep default (%1)").arg(ui->http_version->itemText(overrideIndex(std::optional(defaults.httpVersion)))));
    if (auto *model = qobject_cast<QStandardItemModel *>(ui->tls_version->model()); model && !QSslSocket::isProtocolSupported(QSsl::TlsV1_3)) {
        model->item(overrideIndex(std::optional(Configs::subTlsVersion::tls13)))->setEnabled(false);
    }
    ui->user_agent->setPlaceholderText(defaults.userAgent);
    ui->hwid->setPlaceholderText(defaults.device.hwid);
    ui->hwid_os->setPlaceholderText(defaults.device.os);
    ui->hwid_os_version->setPlaceholderText(defaults.device.osVersion);
    ui->hwid_model->setPlaceholderText(defaults.device.model);

    ui->user_agent->setText(options.user_agent);
    ui->tls_version->setCurrentIndex(overrideIndex(options.tls_version));
    ui->http_version->setCurrentIndex(overrideIndex(options.http_version));
    ui->send_hwid->setCurrentIndex(static_cast<int>(options.send_hwid));
    ui->hwid->setText(options.hwid);
    ui->hwid_os->setText(options.hwid_os);
    ui->hwid_os_version->setText(options.hwid_os_version);
    ui->hwid_model->setText(options.hwid_model);
    ui->keep_working->setChecked(options.keep_working);
    ui->remove_duplicates->setChecked(options.remove_duplicates);
    ui->remove_insecure->setChecked(options.remove_insecure);
    ui->remove_invalid->setChecked(options.remove_invalid);
    ui->url_test->setChecked(options.url_test);
    ui->remove_unavailable->setChecked(options.remove_unavailable);
    ui->sort_by_latency->setChecked(options.sort_by_latency);
    ui->name_filter->setText(options.name_filter);
    ui->name_exclude->setText(options.name_exclude);
    ui->country_filter->setText(options.country_filter);
    loadTypeExclude();

    connect(ui->send_hwid, &QComboBox::currentIndexChanged, this, [this] { syncHwidFields(); });
    syncHwidFields();

    const auto *checkStyle = ui->url_test->style();
    ui->url_test_follow_ups->setContentsMargins(checkStyle->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, ui->url_test)
                                                    + checkStyle->pixelMetric(QStyle::PM_CheckBoxLabelSpacing, nullptr, ui->url_test),
                                                0, 0, 0);
    connect(ui->url_test, &QCheckBox::toggled, this, [this] { syncUrlTestFollowUps(); });
    syncUrlTestFollowUps();

    connect(ui->country_filter, &QLineEdit::textChanged, this, [this] { syncCountryHint(); });
    syncCountryHint();

    for (QLineEdit *edit : {static_cast<QLineEdit *>(ui->user_agent), static_cast<QLineEdit *>(ui->hwid), static_cast<QLineEdit *>(ui->hwid_os),
                            static_cast<QLineEdit *>(ui->hwid_os_version), static_cast<QLineEdit *>(ui->hwid_model)})
        form->bind(edit, [](const QString &text) { return groupAdvancedHeaderValueError(text); });
    form->bind(ui->name_filter, Subscription::NamePatternProblem);
    form->bind(ui->name_exclude, Subscription::NamePatternProblem);
    form->bind(ui->country_filter, Subscription::CountryRulesProblem);
    form->addRule({ui->update_interval}, [this] {
        const int minutes = ui->update_interval->value();
        if (minutes == 0 || minutes >= 30) return QString();
        return tr("Must be at least 30 minutes, or 0 to keep the default.");
    });

    ADD_ASTERISK(this)
    form->markAll();

    // QScrollArea::sizeHint() caps at 36x24 font cells: the width follows the content, the height stays capped and scrolls.
    for (auto *nested : ui->scroll_content->findChildren<QLayout *>()) nested->activate();
    const auto margins = layout()->contentsMargins();
    const int width = ui->scroll_content->sizeHint().width() + 2 * ui->scroll->frameWidth() +
                      ui->scroll->verticalScrollBar()->sizeHint().width() + margins.left() + margins.right();
    const auto *scr = screen() != nullptr ? screen() : QGuiApplication::primaryScreen();
    if (scr != nullptr) resize(QSize(width, sizeHint().height()).expandedTo(QSize(400, 0)).boundedTo(scr->availableGeometry().size()));
}

DialogEditGroupAdvanced::~DialogEditGroupAdvanced() {
    delete ui;
}

void DialogEditGroupAdvanced::loadTypeExclude() {
    auto *menu = new QMenu(ui->type_exclude);
    menu->installEventFilter(new GroupAdvancedStayOpenFilter(menu));
    ui->type_exclude->setMenu(menu);
    QSet<QString> known;
    for (const auto &protocol : Subscription::FilterProtocols()) {
        known.insert(protocol.id);
        auto *action = menu->addAction(tr(protocol.label));
        action->setCheckable(true);
        action->setData(protocol.id);
        action->setChecked(options.type_exclude.contains(protocol.id));
        connect(action, &QAction::toggled, this, [this] { syncTypeExclude(); });
    }
    for (const auto &id : options.type_exclude) {
        if (!known.contains(id) && !unknownTypes.contains(id)) unknownTypes << id;
    }
    syncTypeExclude();
}

void DialogEditGroupAdvanced::syncHwidFields() {
    const auto mode = static_cast<Configs::sendHwid>(ui->send_hwid->currentIndex());
    const bool sent = mode == Configs::sendHwid::on || (mode == Configs::sendHwid::keepDefault && globalSendHwid);
    const QList<QWidget *> fields{ui->hwid_l, ui->hwid, ui->hwid_os_l, ui->hwid_os,
                                  ui->hwid_os_version_l, ui->hwid_os_version, ui->hwid_model_l, ui->hwid_model};
    for (auto *field : fields) field->setEnabled(sent);
}

void DialogEditGroupAdvanced::syncUrlTestFollowUps() {
    const bool tested = ui->url_test->isChecked();
    ui->remove_unavailable->setEnabled(tested);
    ui->sort_by_latency->setEnabled(tested);
}

void DialogEditGroupAdvanced::syncTypeExclude() {
    QStringList labels;
    for (const auto *action : ui->type_exclude->menu()->actions()) {
        if (action->isChecked()) labels << action->text();
    }
    const QString all = labels.join(QStringLiteral(", "));
    ui->type_exclude->setText(labels.isEmpty() ? tr("None")
                                               : ui->type_exclude->fontMetrics().elidedText(all, Qt::ElideRight, groupAdvancedTypesTextWidth));
    ui->type_exclude->setToolTip(all);
}

void DialogEditGroupAdvanced::syncCountryHint() {
    QStringList problems;
    const auto rules = Subscription::ParseCountryRules(ui->country_filter->text(), &problems);
    QString hint;
    if (problems.isEmpty() && rules.active()) {
        const auto names = [](const QSet<QString> &codes) {
            QStringList sorted(codes.cbegin(), codes.cend());
            sorted.sort();
            for (auto &code : sorted) {
                if (const auto name = CountryCodeToName(code); !name.isEmpty()) code = name;
            }
            return sorted.join(QStringLiteral(", "));
        };
        QStringList summary;
        if (!rules.keep.isEmpty()) summary << tr("Keeps %1.").arg(names(rules.keep));
        if (!rules.drop.isEmpty()) summary << tr("Removes %1.").arg(names(rules.drop));
        const QString warning = profileCount > 0
            ? tr("After each update, profiles whose exit country is unknown get an exit IP test, so the next update can test up to %n profile(s). On a large group this takes a while.", nullptr, profileCount)
            : tr("After each update, profiles whose exit country is unknown get an exit IP test. On a large subscription this takes a while.");
        hint = summary.join(QLatin1Char(' ')) + QLatin1Char('\n') + warning;
    }
    ui->country_hint->setText(hint);
    ui->country_hint->setHidden(hint.isEmpty());
}

void DialogEditGroupAdvanced::accept() {
    if (!form->validateAll()) return;
    options.user_agent = ui->user_agent->text().trimmed();
    options.tls_version = overrideAt<Configs::subTlsVersion>(ui->tls_version->currentIndex());
    options.http_version = overrideAt<Configs::subHttpVersion>(ui->http_version->currentIndex());
    options.send_hwid = static_cast<Configs::sendHwid>(ui->send_hwid->currentIndex());
    options.hwid = ui->hwid->text().trimmed();
    options.hwid_os = ui->hwid_os->text().trimmed();
    options.hwid_os_version = ui->hwid_os_version->text().trimmed();
    options.hwid_model = ui->hwid_model->text().trimmed();
    options.update_interval = ui->update_interval->value();
    const int serverInterval = ui->server_interval->currentIndex();
    options.respect_server_interval = serverInterval > 0 ? std::optional<bool>(serverInterval == 1) : std::nullopt;
    options.keep_working = ui->keep_working->isChecked();
    options.remove_duplicates = ui->remove_duplicates->isChecked();
    options.remove_insecure = ui->remove_insecure->isChecked();
    options.remove_invalid = ui->remove_invalid->isChecked();
    options.url_test = ui->url_test->isChecked();
    options.remove_unavailable = ui->remove_unavailable->isChecked();
    options.sort_by_latency = ui->sort_by_latency->isChecked();
    options.name_filter = ui->name_filter->text().trimmed();
    options.name_exclude = ui->name_exclude->text().trimmed();
    QStringList types;
    for (const auto *action : ui->type_exclude->menu()->actions()) {
        if (action->isChecked()) types << action->data().toString();
    }
    options.type_exclude = types + unknownTypes;
    options.country_filter = Subscription::NormalizeCountryRules(ui->country_filter->text());
    QDialog::accept();
}
