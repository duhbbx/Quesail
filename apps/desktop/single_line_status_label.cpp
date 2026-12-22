// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "single_line_status_label.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDialog>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPlainTextEdit>
#include <QToolTip>
#include <QVBoxLayout>

namespace quesail::ui {

QString flattenSingleLineStatusText(const QString &raw) {
    if (raw.isEmpty())
        return {};
    QString normalized = raw;
    normalized.remove(QLatin1Char('\r'));
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QString out;
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty())
            continue;
        if (out.isEmpty()) {
            out = trimmed;
        } else if (out.endsWith(QLatin1Char(':')) || out.endsWith(QChar(0xFF1A))) {
            out += QLatin1Char(' ') + trimmed;
        } else {
            out += QStringLiteral(" · ") + trimmed;
        }
    }
    return out;
}

void setStatusLabelTone(QLabel *label, const QString &tone) {
    if (!label)
        return;
    const QString prev = label->property("statusTone").toString();
    if (prev == tone)
        return;
    label->setProperty("statusTone", tone);
    label->update();
}

SingleLineStatusLabel::SingleLineStatusLabel(QWidget *parent)
    : QLabel(parent) {
    setWordWrap(false);
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

SingleLineStatusLabel::SingleLineStatusLabel(const QString &text, QWidget *parent)
    : QLabel(text, parent) {
    setWordWrap(false);
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

int SingleLineStatusLabel::singleLineHeight() const {
    const QMargins m = contentsMargins();
    return fontMetrics().height() + m.top() + m.bottom() + 2;
}

bool SingleLineStatusLabel::isContentInteractive(const QString &raw, const QString &flat) const {
    if (raw.isEmpty())
        return false;
    if (raw.contains(QLatin1Char('\n')))
        return true;
    const int avail = qMax(0, contentsRect().width());
    return fontMetrics().horizontalAdvance(flat) > avail;
}

QSize SingleLineStatusLabel::minimumSizeHint() const {
    return QSize(0, singleLineHeight());
}

QSize SingleLineStatusLabel::sizeHint() const {
    const QString flat = flattenSingleLineStatusText(text());
    if (flat.isEmpty())
        return QSize(0, singleLineHeight());
    const QMargins m = contentsMargins();
    const int w = fontMetrics().horizontalAdvance(flat) + m.left() + m.right() + 4;
    return QSize(qMin(w, 420), singleLineHeight());
}

bool SingleLineStatusLabel::event(QEvent *e) {
    if (e && e->type() == QEvent::ToolTip) {
        const QString raw = text();
        const QString flat = flattenSingleLineStatusText(raw);
        if (isContentInteractive(raw, flat)) {
            QString tip = raw.left(4000);
            tip += QStringLiteral("\n\n") + quesail::trText(QStringLiteral("点击查看或复制完整内容"));
            QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), tip, this);
            return true;
        }
    }
    return QLabel::event(e);
}

void SingleLineStatusLabel::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    const QString raw = text();
    const QString flat = flattenSingleLineStatusText(raw);
    const QRect r = contentsRect();
    const int availW = qMax(0, r.width());
    const QFontMetrics fm = fontMetrics();
    const QString elided = fm.elidedText(flat, Qt::ElideRight, availW);

    const bool interactive = !raw.isEmpty() && (raw.contains(QLatin1Char('\n')) || elided != flat);
    if (interactive != pointerHandActive_) {
        pointerHandActive_ = interactive;
        setCursor(interactive ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }

    if (elided.isEmpty())
        return;

    const auto &c = quesail::activeThemeSpec().colors;
    const QString tone = property("statusTone").toString();
    QColor penColor;
    if (tone == QLatin1String("error")) {
        penColor = QColor(c.danger);
    } else if (tone == QLatin1String("warning")) {
        penColor = QColor(c.warning);
    } else if (tone == QLatin1String("success")) {
        penColor = QColor(c.success);
    } else {
        penColor = palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled,
                                   foregroundRole());
    }

    int hAlign = int(alignment() & Qt::AlignHorizontal_Mask);
    if (hAlign == 0)
        hAlign = Qt::AlignLeft;

    QPainter painter(this);
    painter.setPen(penColor);
    painter.drawText(r, hAlign | Qt::AlignVCenter | Qt::TextSingleLine, elided);
}

void SingleLineStatusLabel::mouseReleaseEvent(QMouseEvent *e) {
    if (e && e->button() == Qt::LeftButton && rect().contains(e->pos())) {
        const QString raw = text();
        const QString flat = flattenSingleLineStatusText(raw);
        if (isContentInteractive(raw, flat)) {
            openDetailDialog();
            e->accept();
            return;
        }
    }
    QLabel::mouseReleaseEvent(e);
}

void SingleLineStatusLabel::contextMenuEvent(QContextMenuEvent *e) {
    const QString raw = text();
    if (raw.isEmpty()) {
        e->ignore();
        return;
    }
    const QString flat = flattenSingleLineStatusText(raw);
    QMenu menu(this);
    QAction *copyAct = menu.addAction(quesail::trText(QStringLiteral("复制完整内容")));
    QAction *viewAct = nullptr;
    if (isContentInteractive(raw, flat))
        viewAct = menu.addAction(quesail::trText(QStringLiteral("查看完整内容")));
    QAction *chosen = menu.exec(e->globalPos());
    if (chosen == copyAct) {
        if (auto *cb = QApplication::clipboard())
            cb->setText(raw);
    } else if (viewAct && chosen == viewAct) {
        openDetailDialog();
    }
}

void SingleLineStatusLabel::openDetailDialog() {
    const QString fullText = text();
    auto *dialog = new QDialog(window());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(quesail::trText(QStringLiteral("状态与消息详情")));
    dialog->resize(560, 260);
    auto *root = new QVBoxLayout(dialog);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    auto *editor = new QPlainTextEdit(dialog);
    editor->setReadOnly(true);
    editor->setProperty("i18nSkip", true);
    editor->setPlainText(fullText);
    root->addWidget(editor, 1);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制")), dialog);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), dialog);
    closeBtn->setDefault(true);
    buttons->addWidget(copyBtn);
    buttons->addWidget(closeBtn);
    root->addLayout(buttons);

    connect(copyBtn, &QPushButton::clicked, dialog, [fullText] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(fullText);
    });
    connect(closeBtn, &QPushButton::clicked, dialog, &QDialog::accept);
    dialog->show();
}

} // namespace quesail::ui
