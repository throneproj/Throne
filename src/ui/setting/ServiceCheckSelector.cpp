#include "include/ui/setting/ServiceCheckSelector.h"

#include "include/engine/tests/ServiceChecks.h"
#include "include/global/Utils.hpp"
#include "include/ui/utils/MenuStayOpen.h"
#include "include/ui/utils/ServiceIcons.h"

#include <QCheckBox>
#include <QEvent>
#include <QGridLayout>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QSet>
#include <QStyle>
#include <QStyleOptionButton>

namespace {
    constexpr int kServiceSelectorIconSize = 16;
    constexpr int kServiceSelectorColumns = 4;
    constexpr int kServicePickerChars = 36;

    // The definitions name categories in English; the known ones get a translation.
    QString serviceSelectorCategoryName(const QString &id, const QString &name) {
        if (id == QLatin1String("ai")) return ServiceCheckSelector::tr("AI");
        if (id == QLatin1String("streaming")) return ServiceCheckSelector::tr("Streaming");
        if (id == QLatin1String("social")) return ServiceCheckSelector::tr("Social");
        if (id == QLatin1String("reputation")) return ServiceCheckSelector::tr("IP reputation");
        return name;
    }

    // Category ids in display order, with "" last for checks whose category the definitions do not list.
    QStringList serviceSelectorCategoryOrder(const Engine::ServiceChecks::Definitions &definitions, QHash<QString, QString> &labels) {
        QStringList order;
        for (const auto &category : definitions.categories) {
            order << category.id;
            labels.insert(category.id, serviceSelectorCategoryName(category.id, category.name));
        }
        if (!labels.contains(QString())) {
            order << QString();
            labels.insert(QString(), ServiceCheckSelector::tr("Other"));
        }
        return order;
    }
}

ServiceCheckSelector::ServiceCheckSelector(const QStringList &disabledIds, QWidget *parent)
    : QWidget(parent), disabled_(disabledIds), grid_(new QGridLayout(this)) {
    grid_->setContentsMargins(0, 0, 0, 0);
    grid_->setColumnStretch(kServiceSelectorColumns + 1, 1);
    showMessage(tr("Loading services"));

    QPointer<ServiceCheckSelector> self(this);
    runOnNewThread([self] {
        const auto definitions = Engine::ServiceChecks::Current();
        runOnUiThread([self, definitions] {
            if (self) self->populate(definitions);
        });
    });
}

QStringList ServiceCheckSelector::disabledIds() const {
    if (!loaded_) return disabled_;
    QSet<QString> listed;
    QStringList unchecked;
    for (const auto &entry : entries_) {
        listed.insert(entry.id);
        if (!entry.box->isChecked()) unchecked << entry.id;
    }
    // Earlier choices keep their order, so an untouched list saves unchanged.
    QStringList ids;
    for (const auto &id : disabled_) {
        if (!listed.contains(id) || unchecked.contains(id)) ids << id;
    }
    for (const auto &id : unchecked) {
        if (!ids.contains(id)) ids << id;
    }
    return ids;
}

void ServiceCheckSelector::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    // The monochrome logos take the text color, which a theme previewed in the same dialog changes.
    if (event->type() == QEvent::PaletteChange) refreshIcons();
}

void ServiceCheckSelector::populate(const Engine::ServiceChecks::Definitions &definitions) {
    if (!definitions.error.isEmpty()) {
        showMessage(tr("Cannot load services: %1").arg(definitions.error));
        return;
    }
    if (definitions.checks.isEmpty()) {
        showMessage(tr("No services available"));
        return;
    }
    delete message_;
    message_ = nullptr;

    QHash<QString, QString> labels;
    const QStringList order = serviceSelectorCategoryOrder(definitions, labels);

    int row = 0;
    for (const auto &key : order) {
        int column = 0;
        for (const auto &check : definitions.checks) {
            if ((labels.contains(check.category) ? check.category : QString()) != key) continue;
            if (column == 0) {
                auto *label = new QLabel(labels.value(key), this);
                label->setTextFormat(Qt::PlainText);
                grid_->addWidget(label, row, 0);
            } else if (column % kServiceSelectorColumns == 0) {
                ++row;
            }
            auto *box = new QCheckBox(QString(check.name).replace(QLatin1Char('&'), QLatin1String("&&")), this);
            box->setIconSize(QSize(kServiceSelectorIconSize, kServiceSelectorIconSize));
            box->setChecked(!disabled_.contains(check.id));
            grid_->addWidget(box, row, 1 + column % kServiceSelectorColumns);
            entries_ << Entry{box, check.id, check.name};
            ++column;
        }
        if (column > 0) ++row;
    }
    refreshIcons();
    loaded_ = true;
}

void ServiceCheckSelector::showMessage(const QString &text) {
    if (message_ == nullptr) {
        message_ = new QLabel(this);
        message_->setTextFormat(Qt::PlainText);
        message_->setWordWrap(true);
        grid_->addWidget(message_, 0, 0, 1, kServiceSelectorColumns + 1);
    }
    message_->setText(text);
}

void ServiceCheckSelector::refreshIcons() {
    const QColor foreground = palette().color(QPalette::WindowText);
    for (const auto &entry : entries_) {
        entry.box->setIcon(QIcon(ServiceIcons::Pixmap(entry.id, entry.name, ServiceIcons::State::Plain, kServiceSelectorIconSize,
                                                      devicePixelRatioF(), foreground)));
    }
}

ServiceCheckPicker::ServiceCheckPicker(const QStringList &chosenIds, QWidget *parent) : QPushButton(parent), chosen_(chosenIds) {
    auto *picker = new QMenu(this);
    picker->installEventFilter(new MenuStayOpenFilter(picker));
    setMenu(picker);
    showMessage(ServiceCheckSelector::tr("Loading services"));

    QPointer<ServiceCheckPicker> self(this);
    runOnNewThread([self] {
        const auto definitions = Engine::ServiceChecks::Current();
        runOnUiThread([self, definitions] {
            if (self) self->populate(definitions);
        });
    });
}

QStringList ServiceCheckPicker::chosenIds() const {
    if (!loaded_) return chosen_;
    QStringList ids;
    for (const auto &entry : entries_) {
        if (entry.action->isChecked()) ids << entry.id;
    }
    return ids;
}

QSize ServiceCheckPicker::sizeHint() const {
    ensurePolished();
    QStyleOptionButton option;
    initStyleOption(&option);
    const QFontMetrics metrics = fontMetrics();
    const QSize content(metrics.averageCharWidth() * kServicePickerChars + style()->pixelMetric(QStyle::PM_MenuButtonIndicator, &option, this),
                        metrics.height());
    return style()->sizeFromContents(QStyle::CT_PushButton, &option, content, this);
}

void ServiceCheckPicker::changeEvent(QEvent *event) {
    QPushButton::changeEvent(event);
    if (event->type() == QEvent::PaletteChange) refreshIcons();
    if (event->type() == QEvent::FontChange) syncText();
}

void ServiceCheckPicker::resizeEvent(QResizeEvent *event) {
    QPushButton::resizeEvent(event);
    syncText();
}

void ServiceCheckPicker::populate(const Engine::ServiceChecks::Definitions &definitions) {
    if (!definitions.error.isEmpty()) {
        showMessage(ServiceCheckSelector::tr("Cannot load services: %1").arg(definitions.error));
        return;
    }
    if (definitions.checks.isEmpty()) {
        showMessage(ServiceCheckSelector::tr("No services available"));
        return;
    }
    menu()->clear();

    QHash<QString, QString> labels;
    const QStringList order = serviceSelectorCategoryOrder(definitions, labels);
    for (const auto &key : order) {
        bool headed = false;
        for (const auto &check : definitions.checks) {
            if ((labels.contains(check.category) ? check.category : QString()) != key) continue;
            if (!headed) menu()->addSection(labels.value(key));
            headed = true;
            auto *action = menu()->addAction(QString(check.name).replace(QLatin1Char('&'), QLatin1String("&&")));
            action->setCheckable(true);
            action->setChecked(chosen_.contains(check.id));
            connect(action, &QAction::toggled, this, [this] {
                syncText();
                emit selectionChanged();
            });
            entries_ << Entry{action, check.id, check.name};
        }
    }
    loaded_ = true;
    message_.clear();
    refreshIcons();
    syncText();
    emit selectionChanged();
}

void ServiceCheckPicker::showMessage(const QString &text) {
    message_ = text;
    menu()->clear();
    menu()->addAction(text)->setEnabled(false);
    syncText();
}

void ServiceCheckPicker::syncText() {
    QString full = message_;
    if (loaded_) {
        QStringList names;
        for (const auto &entry : entries_) {
            if (entry.action->isChecked()) names << entry.name;
        }
        full = names.isEmpty() ? ServiceCheckSelector::tr("Choose services") : names.join(QStringLiteral(", "));
    }
    QStyleOptionButton option;
    initStyleOption(&option);
    // The style's padding, measured on contents wide enough to clear its minimum button width.
    const QSize probe(qMax(width(), 200), fontMetrics().height());
    const int padding = style()->sizeFromContents(QStyle::CT_PushButton, &option, probe, this).width() - probe.width();
    const int room = width() - padding - style()->pixelMetric(QStyle::PM_MenuButtonIndicator, &option, this) - fontMetrics().averageCharWidth();
    const QString shown = fontMetrics().elidedText(full, Qt::ElideRight, qMax(room, 0));
    setText(QString(shown).replace(QLatin1Char('&'), QLatin1String("&&")));
    setToolTip(shown == full ? QString() : full);
}

void ServiceCheckPicker::refreshIcons() {
    // The menu shows them while the button may be disabled, so they take the active color.
    const QColor foreground = palette().color(QPalette::Active, QPalette::WindowText);
    for (const auto &entry : entries_) {
        entry.action->setIcon(QIcon(ServiceIcons::Pixmap(entry.id, entry.name, ServiceIcons::State::Plain, kServiceSelectorIconSize,
                                                         devicePixelRatioF(), foreground)));
    }
}
