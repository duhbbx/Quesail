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
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStyle>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kCopyIconSize = 18;
constexpr int kCopyIconGap = 4;
constexpr int kIndicatorDotSize = 6;
constexpr int kIndicatorReserve = 12;

StatusTone statusToneFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("error") || lower == QLatin1String("danger"))
        return StatusTone::Error;
    if (lower == QLatin1String("warning"))
        return StatusTone::Warning;
    if (lower == QLatin1String("success"))
        return StatusTone::Success;
    if (lower == QLatin1String("info"))
        return StatusTone::Info;
    if (lower == QLatin1String("muted"))
        return StatusTone::Muted;
    return StatusTone::Normal;
}

QString statusToneKey(StatusTone tone) {
    switch (tone) {
    case StatusTone::Error: return QStringLiteral("error");
    case StatusTone::Warning: return QStringLiteral("warning");
    case StatusTone::Success: return QStringLiteral("success");
    case StatusTone::Info: return QStringLiteral("info");
    case StatusTone::Muted: return QStringLiteral("muted");
    case StatusTone::Normal:
    default: return QStringLiteral("normal");
    }
}

void drawCopyIcon(QPainter &painter, const QRect &rect, const QColor &color) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color, 1.25);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const QRectF c = QRectF(rect).adjusted(4.0, 4.0, -4.0, -4.0);
    const QRectF backRect(c.left(), c.top(), c.width() * 0.72, c.height() * 0.72);
    const QRectF frontRect(c.left() + c.width() * 0.28, c.top() + c.height() * 0.28,
                           c.width() * 0.72, c.height() * 0.72);
    painter.drawRoundedRect(frontRect, 1.2, 1.2);
    painter.drawLine(QPointF(backRect.left(), backRect.bottom()),
                     QPointF(backRect.left(), backRect.top()));
    painter.drawLine(QPointF(backRect.left(), backRect.top()),
                     QPointF(backRect.right(), backRect.top()));
    painter.restore();
}

} // namespace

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
    const QString normalized = statusToneKey(statusToneFromKey(tone));
    const QString prev = label->property("statusTone").toString();
    if (prev == normalized)
        return;
    label->setProperty("statusTone", normalized);
    if (!dynamic_cast<SingleLineStatusLabel *>(label)) {
        if (auto *s = label->style()) {
            s->unpolish(label);
            s->polish(label);
        }
    }
    label->update();
}

void setStatusLabelTone(QLabel *label, StatusTone tone) {
    setStatusLabelTone(label, statusToneKey(tone));
}

void setStatusLabelText(QLabel *label, const QString &text, StatusTone tone) {
    if (!label)
        return;
    if (auto *status = dynamic_cast<SingleLineStatusLabel *>(label)) {
        status->setStatus(text, tone);
        return;
    }
    label->setText(text);
    setStatusLabelTone(label, tone);
}

void setStatusLabelDetailSql(QLabel *label, const QString &sql) {
    if (auto *status = dynamic_cast<SingleLineStatusLabel *>(label))
        status->setDetailSql(sql);
}

SingleLineStatusLabel::SingleLineStatusLabel(QWidget *parent)
    : QLabel(parent) {
    setWordWrap(false);
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setMouseTracking(true);
}

SingleLineStatusLabel::SingleLineStatusLabel(const QString &text, QWidget *parent)
    : QLabel(text, parent) {
    setWordWrap(false);
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setMouseTracking(true);
}

void SingleLineStatusLabel::setStatus(const QString &text, StatusTone tone) {
    copiedFlash_ = false;
    ++copyFlashSeq_;
    detailSql_.clear();
    setText(text);
    setStatusLabelTone(this, tone);
    updateGeometry();
    update();
}

void SingleLineStatusLabel::setError(const QString &text) {
    setStatus(text, StatusTone::Error);
}

void SingleLineStatusLabel::setWarning(const QString &text) {
    setStatus(text, StatusTone::Warning);
}

void SingleLineStatusLabel::setSuccess(const QString &text) {
    setStatus(text, StatusTone::Success);
}

void SingleLineStatusLabel::setInfo(const QString &text) {
    setStatus(text, StatusTone::Info);
}

void SingleLineStatusLabel::setMuted(const QString &text) {
    setStatus(text, StatusTone::Muted);
}

void SingleLineStatusLabel::setDetailSql(const QString &sql) {
    detailSql_ = sql.trimmed();
    update();
}

QString SingleLineStatusLabel::detailSql() const {
    return detailSql_;
}

StatusTone SingleLineStatusLabel::statusTone() const {
    return statusToneFromKey(property("statusTone").toString());
}

bool SingleLineStatusLabel::hasCopyAction() const {
    if (text().isEmpty())
        return false;
    const StatusTone tone = statusTone();
    return tone == StatusTone::Error || tone == StatusTone::Warning;
}

int SingleLineStatusLabel::availableTextWidth() const {
    int avail = qMax(0, contentsRect().width());
    if (hasCopyAction()) {
        int reserve = kIndicatorReserve + kCopyIconGap + kCopyIconSize;
        if (copiedFlash_)
            reserve += kCopyIconGap + fontMetrics().horizontalAdvance(quesail::trText(QStringLiteral("已复制")));
        avail = qMax(0, avail - reserve);
    }
    return avail;
}

QRect SingleLineStatusLabel::copyButtonRect() const {
    if (!hasCopyAction())
        return {};
    const QRect r = contentsRect();
    const QString flat = flattenSingleLineStatusText(text());
    const int availW = availableTextWidth();
    const QString elided = fontMetrics().elidedText(flat, Qt::ElideRight, availW);
    const int textW = fontMetrics().horizontalAdvance(elided);
    const int hAlign = int(alignment() & Qt::AlignHorizontal_Mask);
    int textRight = r.left() + kIndicatorReserve + textW;
    if (hAlign == Qt::AlignRight)
        textRight = r.right() - kCopyIconSize - kCopyIconGap;
    else if (hAlign == Qt::AlignHCenter)
        textRight = qMin(r.right() - kCopyIconSize - kCopyIconGap, r.left() + kIndicatorReserve + (r.width() - kIndicatorReserve + textW) / 2);
    int x = qMin(r.right() - kCopyIconSize + 1, textRight + kCopyIconGap);
    if (copiedFlash_) {
        const int badgeW = kCopyIconGap + fontMetrics().horizontalAdvance(quesail::trText(QStringLiteral("已复制")));
        x = qMin(x, r.right() - kCopyIconSize - badgeW + 1);
    }
    x = qMax(r.left() + kIndicatorReserve, x);
    const int y = r.top() + (r.height() - kCopyIconSize) / 2;
    return QRect(x, y, kCopyIconSize, kCopyIconSize);
}

int SingleLineStatusLabel::singleLineHeight() const {
    const QMargins m = contentsMargins();
    return fontMetrics().height() + m.top() + m.bottom() + 2;
}

bool SingleLineStatusLabel::isContentInteractive(const QString &raw, const QString &flat) const {
    if (raw.isEmpty())
        return false;
    if (hasCopyAction() || !detailSql_.isEmpty() || raw.contains(QLatin1Char('\n')))
        return true;
    return fontMetrics().horizontalAdvance(flat) > availableTextWidth();
}

QSize SingleLineStatusLabel::minimumSizeHint() const {
    return QSize(0, singleLineHeight());
}

QSize SingleLineStatusLabel::sizeHint() const {
    const QString flat = flattenSingleLineStatusText(text());
    if (flat.isEmpty())
        return QSize(0, singleLineHeight());
    const QMargins m = contentsMargins();
    int extra = 4;
    if (hasCopyAction())
        extra += kIndicatorReserve + kCopyIconGap + kCopyIconSize;
    const int w = fontMetrics().horizontalAdvance(flat) + m.left() + m.right() + extra;
    return QSize(qMin(w, 460), singleLineHeight());
}

bool SingleLineStatusLabel::event(QEvent *e) {
    if (e && e->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(e);
        if (hasCopyAction() && copyButtonRect().contains(help->pos())) {
            QToolTip::showText(help->globalPos(), quesail::trText(QStringLiteral("复制完整内容")), this);
            return true;
        }
        const QString raw = text();
        const QString flat = flattenSingleLineStatusText(raw);
        if (isContentInteractive(raw, flat)) {
            QString tip = raw.left(4000);
            tip += QStringLiteral("\n\n") + quesail::trText(QStringLiteral("点击查看或复制完整内容"));
            QToolTip::showText(help->globalPos(), tip, this);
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
    const int availW = availableTextWidth();
    const QFontMetrics fm = fontMetrics();
    const QString elided = fm.elidedText(flat, Qt::ElideRight, availW);

    const bool interactive = !raw.isEmpty() && (hasCopyAction() || raw.contains(QLatin1Char('\n')) || elided != flat);
    if (interactive != pointerHandActive_) {
        pointerHandActive_ = interactive;
        setCursor(interactive ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }

    if (elided.isEmpty())
        return;

    const auto &c = quesail::activeThemeSpec().colors;
    const StatusTone tone = statusTone();
    QColor penColor;
    switch (tone) {
    case StatusTone::Error:
        penColor = QColor(c.danger);
        break;
    case StatusTone::Warning:
        penColor = QColor(c.warning);
        break;
    case StatusTone::Success:
        penColor = QColor(c.success);
        break;
    case StatusTone::Info:
        penColor = QColor(c.accent);
        break;
    case StatusTone::Muted:
        penColor = QColor(c.textMuted);
        break;
    case StatusTone::Normal:
    default:
        penColor = palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled,
                                   foregroundRole());
        break;
    }

    int hAlign = int(alignment() & Qt::AlignHorizontal_Mask);
    if (hAlign == 0)
        hAlign = Qt::AlignLeft;

    QRect textRect = r;
    if (hasCopyAction()) {
        textRect.setLeft(r.left() + kIndicatorReserve);
        textRect.setWidth(availW);
    }

    QPainter painter(this);
    if (hasCopyAction()) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(penColor);
        const qreal dotY = r.top() + (r.height() - kIndicatorDotSize) / 2.0;
        painter.drawEllipse(QRectF(r.left() + 1.0, dotY, kIndicatorDotSize, kIndicatorDotSize));
        painter.restore();
    }
    painter.setPen(penColor);
    painter.drawText(textRect, hAlign | Qt::AlignVCenter | Qt::TextSingleLine, elided);

    if (hasCopyAction()) {
        const QRect btnRect = copyButtonRect();
        if (copyHovered_) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(c.bgHover));
            painter.drawRoundedRect(btnRect, 3.0, 3.0);
            painter.restore();
        }
        drawCopyIcon(painter, btnRect, copiedFlash_ ? QColor(c.success) : penColor);
        if (copiedFlash_) {
            const QString badge = quesail::trText(QStringLiteral("已复制"));
            const QRect badgeRect(btnRect.right() + kCopyIconGap, r.top(),
                                  fm.horizontalAdvance(badge) + 2, r.height());
            painter.setPen(QColor(c.success));
            painter.drawText(badgeRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, badge);
        }
    }
}

void SingleLineStatusLabel::mouseMoveEvent(QMouseEvent *e) {
    if (e && hasCopyAction()) {
        const bool hovered = copyButtonRect().contains(e->pos());
        if (hovered != copyHovered_) {
            copyHovered_ = hovered;
            update();
        }
    }
    QLabel::mouseMoveEvent(e);
}

void SingleLineStatusLabel::leaveEvent(QEvent *e) {
    if (copyHovered_) {
        copyHovered_ = false;
        update();
    }
    QLabel::leaveEvent(e);
}

void SingleLineStatusLabel::copyFullText() {
    const QString raw = text();
    if (raw.isEmpty())
        return;
    if (auto *cb = QApplication::clipboard())
        cb->setText(raw);
    copiedFlash_ = true;
    const quint64 seq = ++copyFlashSeq_;
    update();
    QPointer<SingleLineStatusLabel> guard(this);
    QTimer::singleShot(1500, this, [guard, seq] {
        if (!guard || guard->copyFlashSeq_ != seq)
            return;
        guard->copiedFlash_ = false;
        guard->update();
    });
}

void SingleLineStatusLabel::mouseReleaseEvent(QMouseEvent *e) {
    if (e && e->button() == Qt::LeftButton && rect().contains(e->pos())) {
        if (hasCopyAction() && copyButtonRect().contains(e->pos())) {
            copyFullText();
            e->accept();
            return;
        }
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
    QAction *copySqlAct = nullptr;
    if (!detailSql_.isEmpty())
        copySqlAct = menu.addAction(quesail::trText(QStringLiteral("复制 SQL")));
    QAction *viewAct = nullptr;
    if (isContentInteractive(raw, flat))
        viewAct = menu.addAction(quesail::trText(QStringLiteral("查看完整内容")));
    QAction *chosen = menu.exec(e->globalPos());
    if (chosen == copyAct) {
        copyFullText();
    } else if (copySqlAct && chosen == copySqlAct) {
        if (auto *cb = QApplication::clipboard())
            cb->setText(detailSql_);
    } else if (viewAct && chosen == viewAct) {
        openDetailDialog();
    }
}

void SingleLineStatusLabel::openDetailDialog() {
    const QString fullText = text();
    const QString sqlText = detailSql_;
    const auto applyDialogContent = [](QDialog *dlg, const QString &msg, const QString &sql) {
        if (auto *msgEditor = dlg->findChild<QPlainTextEdit *>(
                QStringLiteral("singleLineStatusDetailEditor"))) {
            msgEditor->setPlainText(msg);
        }
        if (auto *sqlEditor = dlg->findChild<QPlainTextEdit *>(
                QStringLiteral("singleLineStatusDetailSqlEditor"))) {
            sqlEditor->setPlainText(sql);
        }
        const bool hasSql = !sql.isEmpty();
        if (auto *sqlContainer = dlg->findChild<QWidget *>(
                QStringLiteral("singleLineStatusDetailSqlContainer"))) {
            sqlContainer->setVisible(hasSql);
        }
        if (auto *copySqlButton = dlg->findChild<QPushButton *>(
                QStringLiteral("singleLineStatusCopySqlButton"))) {
            copySqlButton->setVisible(hasSql);
        }
        if (hasSql && dlg->height() < 380)
            dlg->resize(qMax(dlg->width(), 640), 420);
    };

    QWidget *owner = window() ? window() : this;
    for (QDialog *existing : owner->findChildren<QDialog *>(
             QStringLiteral("singleLineStatusDetailDialog"), Qt::FindDirectChildrenOnly)) {
        if (!existing || existing->isHidden())
            continue;
        applyDialogContent(existing, fullText, sqlText);
        if (existing->isMinimized())
            existing->showNormal();
        existing->raise();
        existing->activateWindow();
        return;
    }

    auto *dialog = new QDialog(owner);
    dialog->setObjectName(QStringLiteral("singleLineStatusDetailDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(quesail::trText(QStringLiteral("状态与消息详情")));
    dialog->resize(sqlText.isEmpty() ? 560 : 640, sqlText.isEmpty() ? 260 : 420);
    auto *root = new QVBoxLayout(dialog);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    auto *editor = new QPlainTextEdit(dialog);
    editor->setObjectName(QStringLiteral("singleLineStatusDetailEditor"));
    editor->setReadOnly(true);
    editor->setProperty("i18nSkip", true);
    editor->setPlainText(fullText);
    root->addWidget(editor, 1);

    auto *sqlContainer = new QWidget(dialog);
    sqlContainer->setObjectName(QStringLiteral("singleLineStatusDetailSqlContainer"));
    auto *sqlLayout = new QVBoxLayout(sqlContainer);
    sqlLayout->setContentsMargins(0, 0, 0, 0);
    sqlLayout->setSpacing(4);
    auto *sqlHeading = new QLabel(quesail::trText(QStringLiteral("对应 SQL 语句")), sqlContainer);
    sqlHeading->setObjectName(QStringLiteral("muted"));
    auto *sqlEditor = new QPlainTextEdit(sqlContainer);
    sqlEditor->setObjectName(QStringLiteral("singleLineStatusDetailSqlEditor"));
    sqlEditor->setReadOnly(true);
    sqlEditor->setProperty("i18nSkip", true);
    sqlEditor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlLayout->addWidget(sqlHeading);
    sqlLayout->addWidget(sqlEditor, 1);
    root->addWidget(sqlContainer, 1);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto *copySqlBtn = new PushButton(quesail::trText(QStringLiteral("复制 SQL")), dialog);
    copySqlBtn->setObjectName(QStringLiteral("singleLineStatusCopySqlButton"));
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制")), dialog);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), dialog);
    closeBtn->setDefault(true);
    buttons->addWidget(copySqlBtn);
    buttons->addWidget(copyBtn);
    buttons->addWidget(closeBtn);
    root->addLayout(buttons);

    QPointer<QPlainTextEdit> editorGuard(editor);
    QPointer<QPlainTextEdit> sqlEditorGuard(sqlEditor);
    QPointer<PushButton> copySqlBtnGuard(copySqlBtn);
    QPointer<PushButton> copyBtnGuard(copyBtn);
    connect(copySqlBtn, &QPushButton::clicked, dialog, [sqlEditorGuard, copySqlBtnGuard] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(sqlEditorGuard ? sqlEditorGuard->toPlainText() : QString{});
        if (copySqlBtnGuard) {
            copySqlBtnGuard->setText(quesail::trText(QStringLiteral("已复制")));
            QTimer::singleShot(1500, copySqlBtnGuard, [copySqlBtnGuard] {
                if (copySqlBtnGuard)
                    copySqlBtnGuard->setText(quesail::trText(QStringLiteral("复制 SQL")));
            });
        }
    });
    connect(copyBtn, &QPushButton::clicked, dialog, [editorGuard, copyBtnGuard] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(editorGuard ? editorGuard->toPlainText() : QString{});
        if (copyBtnGuard) {
            copyBtnGuard->setText(quesail::trText(QStringLiteral("已复制")));
            QTimer::singleShot(1500, copyBtnGuard, [copyBtnGuard] {
                if (copyBtnGuard)
                    copyBtnGuard->setText(quesail::trText(QStringLiteral("复制")));
            });
        }
    });
    connect(closeBtn, &QPushButton::clicked, dialog, &QDialog::accept);
    applyDialogContent(dialog, fullText, sqlText);
    dialog->show();
}

} // namespace quesail::ui
