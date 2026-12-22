// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QLabel>
#include <QString>

class QContextMenuEvent;
class QEvent;
class QMouseEvent;
class QPaintEvent;

namespace quesail::ui {

QString flattenSingleLineStatusText(const QString &raw);
void setStatusLabelTone(QLabel *label, const QString &tone);

class SingleLineStatusLabel : public QLabel {
public:
    explicit SingleLineStatusLabel(QWidget *parent = nullptr);
    explicit SingleLineStatusLabel(const QString &text, QWidget *parent = nullptr);

    bool hasHeightForWidth() const override { return false; }
    int heightForWidth(int) const override { return sizeHint().height(); }
    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;

protected:
    bool event(QEvent *e) override;
    void paintEvent(QPaintEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;

private:
    int singleLineHeight() const;
    bool isContentInteractive(const QString &raw, const QString &flat) const;
    void openDetailDialog();
    bool pointerHandActive_ = false;
};

} // namespace quesail::ui
