#include "include/ui/widget/ResolverSourceWidget.h"

#include "include/database/DatabaseManager.h"
#include "include/database/IpListsRepo.h"
#include "include/global/Utils.hpp"
#include "include/scanner/DefaultIpLists.h"
#include "include/ui/scanner/ScannerUi.h"
#include "include/ui/utils/MyPlainTextEdit.h"
#include "include/ui/utils/NoWheelComboBox.h"
#include "include/ui/utils/ValidationForm.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>

namespace {
    QString resolverSourceLineCheck(Configs::ResolverFlavor flavor, const QString &line) {
        switch (flavor) {
            case Configs::ResolverFlavor::Dnstt:
            case Configs::ResolverFlavor::VayDns:
                return Configs::Checks::DnsttResolverLine(line);
            case Configs::ResolverFlavor::MasterDns:
                return Configs::Checks::MasterDnsResolverLine(line);
            case Configs::ResolverFlavor::Xdns:
                break;
        }
        return Configs::Checks::XdnsResolverLine(line);
    }

    bool resolverSourceListGone(int id) {
        if (id < 0 || Configs::dataManager == nullptr || Configs::dataManager->ipListsRepo == nullptr) return false;
        const auto list = Configs::dataManager->ipListsRepo->GetIpListHeader(id);
        return list == nullptr || list->IsHidden();
    }

    bool resolverSourceListOffered(Configs::ResolverFlavor flavor, const Configs::IpList &list) {
        using namespace Scanner::DefaultIpLists;
        if (flavor != Configs::ResolverFlavor::VayDns) return true;
        return !IsSeeded(list, kIranResolversName) && !IsSeeded(list, kWarpWireGuardName) && !IsSeeded(list, kWarpMasqueName);
    }

    // As the core counts them: lower case, without the trailing dot, each once.
    int resolverSourceDomainCount(const QString &text) {
        QSet<QString> domains;
        for (auto name : text.split(u'\n')) {
            name = name.trimmed().toLower();
            if (name.endsWith(u'.')) name.chop(1);
            if (!name.isEmpty()) domains.insert(name);
        }
        return std::max(int(domains.size()), 1);
    }
}

ResolverSourceWidget::ResolverSourceWidget(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    auto *lines = new MyPlainTextEdit(this);
    lines->setVisibleLines(4);
    lines->setTabChangesFocus(true);
    lines->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_lines = lines;
    layout->addWidget(m_lines);

    m_row = new QHBoxLayout;
    m_ipListLabel = new QLabel(tr("IP list"), this);
    m_ipList = new NoWheelComboBox(this);
    m_ipList->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_ipList->setMinimumContentsLength(16);
    m_ipListLabel->setBuddy(m_ipList);
    const auto hint = tr("Resolvers from this IP list, used after the lines above. Default port: 53.");
    m_ipListLabel->setToolTip(hint);
    m_ipList->setToolTip(hint);
    m_row->addWidget(m_ipListLabel);
    m_row->addWidget(m_ipList, 1);
    m_find = new QPushButton(tr("Find resolvers"), this);
    m_find->setAutoDefault(false);
    m_row->addWidget(m_find);
    layout->addLayout(m_row);

    setFlavor(m_flavor);
    setIpList(-1);
    setProfileId(-1);
    connect(m_lines, &QPlainTextEdit::textChanged, this, &ResolverSourceWidget::changed);
    connect(m_ipList, &QComboBox::currentIndexChanged, this, &ResolverSourceWidget::changed);
    connect(m_find, &QPushButton::clicked, this, [this] { ScannerUi::FindResolvers(m_profileId); });
}

void ResolverSourceWidget::setFlavor(Configs::ResolverFlavor flavor) {
    const bool refill = flavor != m_flavor;
    m_flavor = flavor;
    m_lines->setPlaceholderText(flavor == Configs::ResolverFlavor::Xdns ? tr("One per line. Replaces the resolvers in Finalmask; empty keeps them.")
                                                                         : tr("One per line. Empty uses the system resolver."));
    if (refill) setIpList(save().ipListId);
}

void ResolverSourceWidget::load(const Configs::ResolverSource &source) {
    m_lines->setPlainText(source.lines.join(u'\n'));
    setIpList(source.ipListId);
}

Configs::ResolverSource ResolverSourceWidget::save() const {
    Configs::ResolverSource source;
    source.lines = SplitAndTrim(m_lines->toPlainText(), "\n", false);
    const auto id = m_ipList->currentData();
    source.ipListId = id.isValid() ? id.toInt() : -1;
    return source;
}

void ResolverSourceWidget::setIpList(int id) {
    m_ipList->clear();
    m_ipList->addItem(tr("None"), -1);
    if (Configs::dataManager != nullptr && Configs::dataManager->ipListsRepo != nullptr) {
        for (const auto &list : Configs::dataManager->ipListsRepo->GetAllIpLists()) {
            if (list->id == id || resolverSourceListOffered(m_flavor, *list)) m_ipList->addItem(list->name, list->id);
        }
    }
    // A gone list stays selected, so saving never points the profile at another list by itself.
    if (id >= 0 && m_ipList->findData(id) < 0) m_ipList->insertItem(1, tr("Missing list"), id);
    m_ipList->setCurrentIndex(std::max(0, m_ipList->findData(id)));
}

void ResolverSourceWidget::setProfileId(int id) {
    m_profileId = id;
    m_find->setEnabled(id >= 0);
    m_find->setToolTip(id >= 0 ? tr("Scan for resolvers that relay this profile's tunnel, as last saved.")
                               : tr("Save the profile first; the scan tests the saved profile."));
}

void ResolverSourceWidget::bindValidation(Validation::Form &form, QObject *owner, QPlainTextEdit *domains) {
    if (owner == nullptr) owner = this;
    form.bindLines(m_lines, [this](const QString &line) { return resolverSourceLineCheck(m_flavor, line); }, owner).label(tr("Resolvers"));
    form.addRule({m_ipList}, [this] {
        return resolverSourceListGone(save().ipListId) ? tr("This IP list no longer exists, so it adds no resolvers.") : QString();
    }, owner, Validation::Severity::Warning, m_ipListLabel->text());
    QList<QWidget *> participants{m_lines, m_ipList};
    if (domains != nullptr) participants << domains;
    form.addRule(participants, [this, domains] {
        const int domainCount = domains != nullptr ? resolverSourceDomainCount(domains->toPlainText()) : 1;
        const int limit = Configs::ResolverLimit(m_flavor, domainCount);
        const auto built = Configs::BuildResolvers(save(), m_flavor, {}, domainCount);
        if (!built.error.isEmpty() || built.skipped <= 0) return QString();
        if (m_flavor == Configs::ResolverFlavor::MasterDns)
            return tr("Only the first %1 resolvers are used: MasterDNS takes at most %2 pairs of domain and resolver.")
                .arg(limit)
                .arg(Configs::ResolverLimit(m_flavor));
        return tr("Only the first %1 resolvers are used.").arg(limit);
    }, owner, Validation::Severity::Warning, tr("Resolvers"));
}
