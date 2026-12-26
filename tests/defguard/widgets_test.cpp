#include "include/ui/profile/defguard_widgets.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonObject>
#include <QPushButton>
#include <QScrollBar>
#include <QTest>

class DefguardWidgetsTest : public QObject {
    Q_OBJECT
private slots:
    void locationDetailsAfterEnrollment() {
        QDialog dialog;
        auto *form = new QFormLayout(&dialog);
        auto *actions = new QPushButton("Refresh", &dialog);
        form->addRow(actions);
        actions->hide();
        auto *details = new DefguardUI::LocationDetails(&dialog);
        form->addRow(details);
        form->addRow(new QDialogButtonBox(QDialogButtonBox::Ok, &dialog));
        details->setPlainText("Enroll a device.");
        dialog.show();
        QTRY_VERIFY(details->isVisible());
        const auto initial = dialog.size().expandedTo(QSize(400, 0));
        QJsonObject office{{"allowed_ips", "10.1.2.0/24"}, {"dns", "10.1.2.53, 10.1.2.54"}, {"mfa_enabled", false}};
        actions->show();
        details->setLocation(office);
        dialog.resize(initial);
        QTRY_VERIFY(details->viewport()->height() >= qCeil(details->document()->size().height()));
        QCOMPARE(details->verticalScrollBar()->maximum(), 0);
        QVERIFY(details->toPlainText().contains("10.1.2.54"));
        QVERIFY(details->toPlainText().contains("does not require MFA"));

        auto remote = office;
        remote["location_mfa_mode"] = 2;
        remote["allowed_ips"] = QString("10.1.2.0/24, ").repeated(100);
        details->setLocation(remote);
        QTRY_VERIFY(details->verticalScrollBar()->maximum() > 0);
        QVERIFY(details->toPlainText().contains("MFA is required"));
        QVERIFY(details->height() <= 8 * details->fontMetrics().lineSpacing());
        details->verticalScrollBar()->setValue(details->verticalScrollBar()->maximum());
        details->setLocation(office);
        QTRY_COMPARE(details->verticalScrollBar()->maximum(), 0);
        QVERIFY(details->viewport()->height() >= qCeil(details->document()->size().height()));
    }
};

QTEST_MAIN(DefguardWidgetsTest)
#include "widgets_test.moc"
