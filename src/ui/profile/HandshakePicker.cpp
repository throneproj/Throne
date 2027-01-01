#include "include/ui/profile/HandshakePicker.h"

#include "include/configs/HopPath.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/entities/Profile.h"
#include "include/global/Configs.hpp"
#include "include/ui/setting/route/RouteEditorCommon.h"
#include "include/ui/utils/SearchListPopup.h"
#include "include/ui/utils/ValidationForm.h"

#include <QCheckBox>
#include <QFormLayout>
#include <QListWidgetItem>
#include <QPointer>

#include <functional>
#include <utility>

namespace {
    constexpr int kHandshakePickerMaxProfiles = 200;

    class HandshakePickerPopup : public SearchListPopup {
    public:
        using Pick = std::function<void(int)>;

        HandshakePickerPopup(QWidget* anchorWidget, int currentId, QSet<int> hiddenIds, Pick onPick)
            : SearchListPopup(anchorWidget), current(currentId), hidden(std::move(hiddenIds)), pick(std::move(onPick)) {}

    protected:
        void fill(const QString& needle) override {
            int shown = 0, more = 0;
            for (const auto& [label, id] : RouteEditor::ProfileChoices()) {
                if (hidden.contains(id) || !(needle.isEmpty() || label.contains(needle, Qt::CaseInsensitive))) continue;
                if (shown == kHandshakePickerMaxProfiles && id != current) {
                    ++more;
                    continue;
                }
                if (id != current) ++shown;
                addOption(label, id == current)->setData(optionRole, id);
            }
            if (more > 0) addNote(QCoreApplication::translate("RouteThenPicker", "%n more profiles: type to find them.", nullptr, more));
        }

        std::function<void()> pickOf(const QListWidgetItem* item) override {
            return [callback = pick, id = item->data(optionRole).toInt()] { callback(id); };
        }

    private:
        int current;
        QSet<int> hidden;
        Pick pick;
    };
} // namespace

HandshakePicker::HandshakePicker(QWidget* parent) : QComboBox(parent), enable(new QCheckBox(tr("Proxy handshake through"), parent)) {
    RouteEditor::EditorOpened();
    setPlaceholderText(tr("Select a profile"));
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    setMinimumContentsLength(12);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(enable->text());
    connect(enable, &QCheckBox::toggled, this, &HandshakePicker::refresh);
    refresh();
}

HandshakePicker::~HandshakePicker() {
    RouteEditor::EditorClosed();
}

void HandshakePicker::addTo(QFormLayout* form, int row) {
    form->insertRow(row, enable, this);
}

void HandshakePicker::load(const std::shared_ptr<Configs::Profile>& profile) {
    ent = profile;
    enable->setChecked(profile->handshake_via >= 0);
    setProfile(profile->handshake_via);
}

void HandshakePicker::store() const {
    ent->handshake_via = enable->isChecked() ? carrier : -1;
}

void HandshakePicker::bindValidation(Validation::Form& form) {
    connect(enable, &QCheckBox::toggled, &form, &Validation::Form::refresh);
    form.addRule({this}, [this] {
        if (!isEnabled()) return QString();
        if (carrier < 0) return tr("Select the profile that carries the handshake.");
        auto draft = *ent;
        draft.handshake_via = carrier;
        return Configs::HandshakeProblem(std::make_shared<Configs::Profile>(draft), [](int id) { return Configs::dataManager->profilesRepo->GetProfile(id); });
    }, this);
}

void HandshakePicker::setBlocked(const QString& reason) {
    blocked = reason;
    refresh();
}

void HandshakePicker::showPopup() {
    auto hidden = Configs::UnroutableProfiles();
    QStringList unusable{"autoselector", "direct", "shadowtls"};
    if (ent == nullptr || ent->Masque() == nullptr) unusable << "masterdns" << "ssh";
    for (const auto& type : std::as_const(unusable)) {
        for (const int id : Configs::dataManager->profilesRepo->GetProfileIdsByType(type)) hidden.insert(id);
    }
    if (ent != nullptr) hidden.insert(ent->id);
    (new HandshakePickerPopup(this, carrier, std::move(hidden), [guard = QPointer(this)](int id) {
        if (guard != nullptr) guard->setProfile(id);
    }))->popUp();
}

void HandshakePicker::setProfile(int id) {
    carrier = id;
    clear();
    if (id >= 0) addItem(RouteEditor::ProfileLabel(id));
    setCurrentIndex(id >= 0 ? 0 : -1);
    refresh();
}

void HandshakePicker::refresh() {
    enable->setEnabled(blocked.isEmpty());
    enable->setToolTip(blocked.isEmpty() ? tr("Only the handshake goes through that profile; the traffic goes straight to the server.") : blocked);
    setEnabled(blocked.isEmpty() && enable->isChecked());
    setToolTip(carrier >= 0 ? currentText() : QString());
}
