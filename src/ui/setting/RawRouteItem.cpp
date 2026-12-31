#include "include/ui/setting/RawRouteItem.h"

#include "include/configs/HopPath.h"
#include "include/global/Configs.hpp"
#include "include/ui/widget/json/JsonIssueList.h"
#include "include/ui/widget/json/SchemaStore.h"
#include "include/ui/setting/RouteDnsEditor.h"
#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/setting/route/RouteEditorCommon.h"
#include "include/ui/utils/GuiUtils.hpp"
#include "include/ui/utils/ValidationForm.h"

#include <QAbstractItemView>
#include <QAbstractProxyModel>
#include <QCheckBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStringListModel>
#include <QTabWidget>
#include <QTextBlock>

#include <algorithm>

RawRouteEdit::RawRouteEdit(QWidget* parent) : JsonCodeEdit(parent) {
    completer = new QCompleter(this);
    completer->setModel(new QStringListModel(completer));
    completer->setWidget(this);
    completer->setCompletionMode(QCompleter::PopupCompletion);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    connect(completer, qOverload<const QModelIndex&>(&QCompleter::activated),
            this, &RawRouteEdit::insertOutboundCompletion);
}

void RawRouteEdit::setOutboundItems(const QList<QPair<QString, int>>& items) {
    QStringList display;
    outboundIds.clear();
    for (const auto& [text, id] : items) {
        display << text;
        outboundIds << id;
    }
    completer->setModel(new QStringListModel(display, completer));
}

bool RawRouteEdit::outboundContext(QString* partial) const {
    const QTextCursor tc = textCursor();
    const QString line = tc.block().text().left(tc.positionInBlock());
    // cursor is in a bare (unquoted) value right after "outbound": or "final":
    static const QRegularExpression re(QStringLiteral(R"rx("(?:outbound|final)"\s*:\s*([^",}\]\s]*)$)rx"));
    const auto m = re.match(line);
    if (!m.hasMatch()) return false;
    if (partial) *partial = m.captured(1);
    return true;
}

void RawRouteEdit::insertOutboundCompletion(const QModelIndex& index) {
    if (!index.isValid()) return;
    const auto* matches = static_cast<QAbstractProxyModel*>(completer->completionModel());
    const auto id = QString::number(outboundIds.at(matches->mapToSource(index).row()));
    QTextCursor tc = textCursor();
    tc.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, completer->completionPrefix().length());
    tc.removeSelectedText();
    tc.insertText(id);
    setTextCursor(tc);
}

void RawRouteEdit::updateCompleter() {
    QString partial;
    if (!outboundContext(&partial)) {
        completer->popup()->hide();
        return;
    }
    if (partial != completer->completionPrefix()) {
        completer->setCompletionPrefix(partial);
        completer->popup()->setCurrentIndex(completer->completionModel()->index(0, 0));
    }
    QRect cr = cursorRect();
    cr.setWidth(completer->popup()->sizeHintForColumn(0) + completer->popup()->verticalScrollBar()->sizeHint().width());
    completer->complete(cr);
}

void RawRouteEdit::keyPressEvent(QKeyEvent* e) {
    if (completer->popup()->isVisible()) {
        switch (e->key()) {
            case Qt::Key_Enter:
            case Qt::Key_Return:
            case Qt::Key_Escape:
            case Qt::Key_Tab:
            case Qt::Key_Backtab:
                e->ignore();
                return;
            default:
                break;
        }
    }

    JsonCodeEdit::keyPressEvent(e);
    updateCompleter();
}

RawRouteItem::RawRouteItem(QWidget* parent, const std::shared_ptr<Configs::RouteProfile>& routeChain) : QDialog(parent) {
    RouteEditor::EditorOpened();
    setWindowTitle(tr("Raw Routing Profile"));
    chain = std::make_shared<Configs::RouteProfile>(*routeChain);
    chain->isRaw = true;

    auto* layout = new QVBoxLayout(this);

    auto* form = new QFormLayout();
    nameEdit = new QLineEdit(chain->name, this);
    form->addRow(tr("Name"), nameEdit);
    layout->addLayout(form);

    auto* tabs = new QTabWidget(this);
    auto* routePage = new QWidget(tabs);
    auto* routeLayout = new QVBoxLayout(routePage);
    tabs->addTab(routePage, tr("Route"));
    dnsEditor = new RouteDnsEditor(*chain, tabs);
    tabs->addTab(dnsEditor, tr("DNS"));
    layout->addWidget(tabs, 1);

    preventCheck = new QCheckBox(tr("Prevent modifications"), this);
    preventCheck->setChecked(chain->preventModifications);
    preventCheck->setToolTip(tr("Use the route object as written; Throne adds only the rules that Xray profiles and endpoints need."));
    routeLayout->addWidget(preventCheck);
    MarkToolTips(this);

    jsonEdit = new RawRouteEdit(this);
    if (auto validator = JsonEdit::SingBoxValidator(JsonEdit::SingBox::Route)) {
        // Throne writes profile ids where sing-box writes outbound tags; TranslateRawOutbounds swaps them at build time.
        validator->AllowExtraType(QStringLiteral("outbound"), JsonEdit::ValueType::Number);
        validator->AllowExtraType(QStringLiteral("final"), JsonEdit::ValueType::Number);
        validator->AllowExtraType(QStringLiteral("tag"), JsonEdit::ValueType::Number);
        routeValidator = validator;
        jsonEdit->setValidator(validator);
    }
    jsonEdit->setPlainText(chain->rawRoute.isEmpty()
        ? QStringLiteral("{\n"
                         "  \"rules\": [\n"
                         "    {\n"
                         "      \"domain_suffix\": [\".example.com\"],\n"
                         "      \"outbound\": -2\n"
                         "    }\n"
                         "  ],\n"
                         "  \"final\": -1\n"
                         "}")
        : chain->rawRoute);
    routeLayout->addWidget(jsonEdit, 1);

    QList<QPair<QString, int>> items{{QStringLiteral("proxy"), -1}, {QStringLiteral("direct"), -2}, {QStringLiteral("warp-bypass"), Configs::warpBypassID}};
    const auto unroutable = Configs::UnroutableProfiles();
    for (const auto& choice : RouteEditor::ProfileChoices()) {
        if (!unroutable.contains(choice.second)) items << choice;
    }
    jsonEdit->setOutboundItems(items);

    issueList = new JsonEdit::JsonIssueList(this);
    issueList->attach(jsonEdit);
    routeLayout->addWidget(issueList);

    validateLabel = new QLabel(this);
    routeLayout->addWidget(validateLabel);
    const auto refreshStatus = [this] {
        validateLabel->setText(jsonEdit->statusText());
        const auto &tk = themeManager()->tokens;
        validateLabel->setStyleSheet(QStringLiteral("color: %1;")
                                         .arg((jsonEdit->hasErrors() ? tk.danger : tk.success).name()));
    };
    connect(jsonEdit, &JsonEdit::JsonCodeEdit::issuesChanged, this, refreshStatus);
    refreshStatus();

    auto* formatBtn = new QPushButton(tr("Format JSON"), this);
    connect(formatBtn, &QPushButton::clicked, this, [this] {
        if (!jsonEdit->formatDocument()) MessageBoxInfo(tr("Raw routing profile"), tr("The route must be a valid JSON object"));
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, this);
    auto* bottom = new QHBoxLayout();
    bottom->addWidget(formatBtn);
    bottom->addStretch();
    bottom->addWidget(buttons);
    layout->addLayout(bottom);

    dnsForm = new Validation::Form(this);
    dnsForm->attachStatus(buttons);
    dnsEditor->bindTo(dnsForm);
    dnsForm->markAll();

    connect(buttons, &QDialogButtonBox::accepted, this, &RawRouteItem::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    resize(640, 520);
}

RawRouteItem::~RawRouteItem() {
    RouteEditor::EditorClosed();
}

void RawRouteItem::accept() {
    if (!dnsForm->validateAll()) return;
    chain->name = nameEdit->text().trimmed();
    if (chain->name.isEmpty()) {
        MessageBoxWarning(tr("Invalid operation"), tr("Cannot create routing profile with empty name"));
        return;
    }
    const auto doc = QJsonDocument::fromJson(jsonEdit->toPlainText().toUtf8());
    if (!doc.isObject()) {
        MessageBoxWarning(tr("Invalid routing profile"), tr("The route must be a valid JSON object"));
        return;
    }
    // setValidator re-checks right away.
    if (routeValidator != nullptr) jsonEdit->setValidator(routeValidator);
    const auto problems = std::count_if(jsonEdit->issues().cbegin(), jsonEdit->issues().cend(),
                                        [](const JsonEdit::Issue& issue) { return issue.severity == JsonEdit::Severity::Error; });
    if (problems > 0) {
        QMessageBox box(QMessageBox::Warning, tr("Raw routing profile"),
                        tr("The route has %n schema problem(s), and the core will likely refuse to start with it. Save anyway?", "", static_cast<int>(problems)),
                        QMessageBox::Save | QMessageBox::Cancel, this);
        box.setDefaultButton(QMessageBox::Cancel);
        if (box.exec() != QMessageBox::Save) return;
    }
    chain->isRaw = true;
    chain->preventModifications = preventCheck->isChecked();
    chain->rawRoute = QJsonObject2QString(doc.object(), false);
    dnsEditor->applyTo(*chain);
    emit settingsChanged(chain);
    QDialog::accept();
}
