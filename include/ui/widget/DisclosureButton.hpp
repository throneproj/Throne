#pragma once

#include <QToolButton>

// The header of a section that folds: a chevron, the title, then a line to the section's far edge. Checked is open.
class DisclosureButton : public QToolButton {
    Q_OBJECT

public:
    explicit DisclosureButton(QWidget *parent = nullptr);
    explicit DisclosureButton(const QString &text, QWidget *parent = nullptr);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    int titleWidth() const;
};
