#include "message_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QLayout>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

class TranslatedButtonBox final : public QDialogButtonBox {
public:
    using QDialogButtonBox::QDialogButtonBox;

protected:
    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::LanguageChange)
            return true;
        const bool handled = QDialogButtonBox::event(ev);
        if (ev->type() == QEvent::Polish || ev->type() == QEvent::StyleChange || ev->type() == QEvent::Show) {
            for (QAbstractButton* button : buttons()) {
                if (!button)
                    continue;
                const QString key = button->property("_qI18nKey").toString();
                if (!key.isEmpty()) {
                    const QString tr = quesail::trText(key);
                    button->setProperty("_qI18nOut", tr);
                    button->setProperty("_qI18nTouched", true);
                    if (button->text() != tr)
                        button->setText(tr);
                }
            }
        }
        return handled;
    }
};

QString buttonLabel(QMessageBox::StandardButton button) {
    switch (button) {
    case QMessageBox::Ok: return "确定";
    case QMessageBox::Yes: return "确认";
    case QMessageBox::No: return "否";
    case QMessageBox::Save: return "保存";
    case QMessageBox::Discard: return "不保存";
    case QMessageBox::Cancel: return "取消";
    case QMessageBox::Close: return "关闭";
    default: return {};
    }
}

QPixmap messageIcon(QMessageBox::Icon icon) {
    const auto spec = quesail::activeThemeSpec();
    const QString key = spec.id + QLatin1Char(':') + QString::number(int(icon));
    static QHash<QString, QPixmap> cache;
    if (const auto it = cache.constFind(key); it != cache.cend())
        return *it;
    const auto c = spec.colors;
    const bool alert = icon == QMessageBox::Question || icon == QMessageBox::Warning ||
                       icon == QMessageBox::Critical;
    QPixmap tile(76, 76);
    tile.setDevicePixelRatio(2);
    tile.fill(Qt::transparent);
    QPainter painter(&tile);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(alert ? c.badgeTestBg : c.accentSoft));
    painter.drawRoundedRect(QRectF(0, 0, 38, 38), 4, 4);
    if (alert) {
        painter.setPen(QPen(QColor(c.warning), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        QPainterPath outline;
        outline.moveTo(17, 10.5);
        outline.quadTo(19, 7, 21, 10.5);
        outline.lineTo(29.5, 25);
        outline.quadTo(31.2, 28, 27.5, 28);
        outline.lineTo(10.5, 28);
        outline.quadTo(6.8, 28, 8.5, 25);
        outline.closeSubpath();
        painter.drawPath(outline);
        painter.drawLine(QPointF(19, 15.5), QPointF(19, 20.5));
        painter.drawPoint(QPointF(19, 24));
    } else {
        quickActionIcon(QuickActionIcon::Info, false, QColor(c.accent))
            .paint(&painter, QRect(8, 8, 22, 22));
    }
    cache.insert(key, tile);
    return tile;
}

QMessageBox::StandardButton runMessage(QMessageBox::Icon icon, QWidget* parent, const QString& title,
                                      const QString& text, QMessageBox::StandardButtons buttons,
                                      QMessageBox::StandardButton defaultButton) {
    MessageDialog dialog(icon, title, text, buttons, parent);
    if (defaultButton != QMessageBox::NoButton) dialog.setDefaultButton(defaultButton);
    return static_cast<QMessageBox::StandardButton>(dialog.exec());
}

} // namespace

MessageDialog::MessageDialog(QMessageBox::Icon icon, const QString& title, const QString& text,
                             QMessageBox::StandardButtons buttons, QWidget* parent)
    : QDialog(parent), text_(new QLabel(text)), informative_(new QLabel),
      body_(new QScrollArea(this)),
      reveal_(new PushButton(quesail::trText(QStringLiteral("显示详情")))), buttons_(new TranslatedButtonBox(this)) {
    setObjectName("messageDialog");
    setProperty("quesailMessageDialog", true);
    setWindowTitle(title);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    const QApplication *app = qobject_cast<QApplication *>(QCoreApplication::instance());
    if (!app || app->property("_quesailAppliedThemeKey").toString().isEmpty()) {
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        const auto &ed = spec.editor;
        setStyleSheet(QStringLiteral(R"(
        QDialog[quesailMessageDialog="true"] { color:%1; background:%2; }
        QWidget#messageHeader, QWidget#messageBody { background:%2; }
        QDialog[quesailMessageDialog="true"] QLabel { background:transparent; color:%1; border:0; }
        QLabel#messageTitle { font-size:17px; font-weight:600; color:%1; }
        QLabel#messageDescription, QLabel#messageInformative { font-size:13px; }
        QLabel#messageInformative { color:%3; }
        QLabel#messageDialogCopied { font-size:12px; color:%16; background:transparent; border:0; }
        QScrollArea#messageScroll { background:%2; border:0; }
        QWidget#messageFooter { background:%4; border-top:1px solid %5; }
        QDialog[quesailMessageDialog="true"] QPushButton { background:%2; border:1px solid %6; border-radius:3px;
                      min-height:18px; min-width:56px; padding:3px 10px; color:%1; }
        QDialog[quesailMessageDialog="true"] QPushButton:hover { background:%7; border-color:%8; }
        QDialog[quesailMessageDialog="true"] QPushButton:pressed { background:%9; }
        QDialog[quesailMessageDialog="true"] QPushButton[messagePrimary=true] { background:%10; border-color:%10; color:white; }
        QDialog[quesailMessageDialog="true"] QPushButton[messagePrimary=true]:hover { background:%11; border-color:%11; }
        QDialog[quesailMessageDialog="true"] QPushButton[messageDiscard=true] { color:%12; }
        QDialog[quesailMessageDialog="true"] QPushButton:focus { border:2px solid %8; padding:2px 9px; }
        QDialog[quesailMessageDialog="true"] QPlainTextEdit { background:%13; color:%1; border:1px solid %5; border-radius:3px; selection-background-color:%14; selection-color:%15; }
    )")
                          .arg(c.textPrimary, c.bgSurface, c.textSecondary, c.bgPanelHeader, c.borderSubtle,
                               c.border, c.bgHover, c.borderFocus, c.bgPressed, c.accent, c.accentHover,
                               c.danger, c.bgCanvas, ed.selectionBg, ed.selectionFg, c.accentText));
    }

    auto* layout = new QVBoxLayout(this);
    mainLayout_ = layout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->setSizeConstraint(QLayout::SetFixedSize);

    auto* header = new QWidget(this);
    header->setObjectName("messageHeader");
    auto* heading = new QHBoxLayout(header);
    heading->setContentsMargins(20, 17, 20, 8);
    heading->setSpacing(11);
    auto* artwork = new QLabel(header);
    artwork->setPixmap(messageIcon(icon));
    heading->addWidget(artwork);
    auto* titleLabel = new QLabel(title, header);
    titleLabel->setObjectName("messageTitle");
    titleLabel->setTextFormat(Qt::PlainText);
    titleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titleLabel->setWordWrap(true);
    heading->addWidget(titleLabel, 1);
    layout->addWidget(header);

    auto* content = new QWidget;
    content->setObjectName("messageBody");
    auto* paragraphs = new QVBoxLayout(content);
    paragraphs->setContentsMargins(20, 0, 20, 17);
    paragraphs->setSpacing(8);
    text_->setObjectName("messageDescription");
    informative_->setObjectName("messageInformative");
    text_->setTextFormat(Qt::PlainText);
    informative_->setTextFormat(Qt::PlainText);
    for (auto* label : {text_, informative_}) {
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        paragraphs->addWidget(label);
    }
    informative_->hide();
    body_->setObjectName("messageScroll");
    body_->setWidget(content);
    body_->setWidgetResizable(true);
    body_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(body_);

    auto* footer = new QWidget(this);
    footer_ = footer;
    footer->setObjectName("messageFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    auto* actions = new QHBoxLayout(footer);
    actions->setContentsMargins(14, 11, 14, 11);
    reveal_->setObjectName("showMessageDetails");
    reveal_->setAutoDefault(false);
    reveal_->hide();
    connect(reveal_, &QPushButton::clicked, this, [this] {
        ensureDetailsArea();
        const bool expanded = detailArea_->isHidden();
        detailArea_->setVisible(expanded);
        reveal_->setText(quesail::trText(expanded ? QStringLiteral("收起详情") : QStringLiteral("显示详情")));
    });
    copyButton_ = new PushButton(quesail::trText(QStringLiteral("复制信息")), footer);
    copyButton_->setObjectName("copyMessageDialogText");
    copyButton_->setAutoDefault(false);
    copyButton_->setVisible(icon == QMessageBox::Warning || icon == QMessageBox::Critical);
    copiedHint_ = new QLabel(quesail::trText(QStringLiteral("已复制")), footer);
    copiedHint_->setObjectName("messageDialogCopied");
    copiedHint_->setTextFormat(Qt::PlainText);
    copiedHint_->hide();
    connect(copyButton_, &QPushButton::clicked, this, [this] {
        if (auto* clipboard = QApplication::clipboard())
            clipboard->setText(copyableText());
        if (copiedHint_)
            copiedHint_->show();
    });
    actions->addWidget(reveal_);
    actions->addWidget(copyButton_);
    actions->addWidget(copiedHint_);
    actions->addStretch();
    actions->addWidget(buttons_);
    layout->addWidget(footer);

    buttons_->setStandardButtons(QDialogButtonBox::StandardButtons(static_cast<int>(buttons)));
    for (auto* candidate : buttons_->buttons()) {
        const auto standard = static_cast<QMessageBox::StandardButton>(buttons_->standardButton(candidate));
        const auto label = buttonLabel(standard);
        if (!label.isEmpty()) {
            const QString translated = quesail::trText(label);
            candidate->setProperty("_qI18nKey", label);
            candidate->setProperty("_qI18nOut", translated);
            candidate->setProperty("_qI18nTouched", true);
            candidate->setText(translated);
        }
        if (standard == QMessageBox::Discard) candidate->setProperty("messageDiscard", true);
        const auto role = buttons_->buttonRole(candidate);
        if (role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole)
            candidate->setProperty("messagePrimary", true);
    }
    connect(buttons_, &QDialogButtonBox::clicked, this, [this](QAbstractButton* clicked) {
        clickedButton_ = clicked;
        const auto standard = buttons_->standardButton(clicked);
        done(standard == QDialogButtonBox::NoButton ? int(QDialog::Accepted) : int(standard));
    });
}

QMessageBox::StandardButton MessageDialog::question(QWidget* parent, const QString& title, const QString& text,
    QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton) {
    return runMessage(QMessageBox::Question, parent, title, text, buttons, defaultButton);
}

QMessageBox::StandardButton MessageDialog::warning(QWidget* parent, const QString& title, const QString& text,
    QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton) {
    return runMessage(QMessageBox::Warning, parent, title, text, buttons, defaultButton);
}

QMessageBox::StandardButton MessageDialog::information(QWidget* parent, const QString& title, const QString& text,
    QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton) {
    return runMessage(QMessageBox::Information, parent, title, text, buttons, defaultButton);
}

QPushButton* MessageDialog::addButton(const QString& text, QMessageBox::ButtonRole role) {
    auto* push = new PushButton(text, buttons_);
    if (role == QMessageBox::AcceptRole || role == QMessageBox::YesRole)
        push->setProperty("messagePrimary", true);
    buttons_->addButton(push, static_cast<QDialogButtonBox::ButtonRole>(role));
    return push;
}

QPushButton* MessageDialog::addButton(QMessageBox::StandardButton standard) {
    auto* push = buttons_->addButton(static_cast<QDialogButtonBox::StandardButton>(standard));
    const auto label = buttonLabel(standard);
    if (push && !label.isEmpty()) {
        const QString translated = quesail::trText(label);
        push->setProperty("_qI18nKey", label);
        push->setProperty("_qI18nOut", translated);
        push->setProperty("_qI18nTouched", true);
        push->setText(translated);
    }
    if (push) {
        const auto role = buttons_->buttonRole(push);
        if (role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole)
            push->setProperty("messagePrimary", true);
    }
    return push;
}

QPushButton* MessageDialog::button(QMessageBox::StandardButton standard) const {
    return buttons_->button(static_cast<QDialogButtonBox::StandardButton>(standard));
}

void MessageDialog::setDefaultButton(QMessageBox::StandardButton standard) {
    setDefaultButton(button(standard));
}

void MessageDialog::setDefaultButton(QPushButton* button) {
    defaultButton_ = button;
    if (button) button->setDefault(true);
}

void MessageDialog::ensureDetailsArea() {
    if (details_)
        return;
    detailArea_ = new QWidget(this);
    auto* detailLayout = new QVBoxLayout(detailArea_);
    detailLayout->setContentsMargins(20, 0, 20, 12);
    details_ = new QPlainTextEdit(detailArea_);
    details_->setReadOnly(true);
    details_->setAccessibleName("详细信息");
    details_->setFixedHeight(145);
    detailLayout->addWidget(details_);
    detailArea_->hide();
    if (mainLayout_)
        mainLayout_->insertWidget(qMax(0, mainLayout_->count() - 1), detailArea_);
}

QString MessageDialog::text() const { return text_->text(); }
QString MessageDialog::detailedText() const { return details_ ? details_->toPlainText() : QString{}; }

void MessageDialog::setInformativeText(const QString& text) {
    informative_->setText(text);
    informative_->setVisible(!text.isEmpty());
}

QString MessageDialog::copyableText() const {
    QStringList parts;
    if (text_ && !text_->text().trimmed().isEmpty())
        parts << text_->text();
    if (informative_ && !informative_->text().trimmed().isEmpty())
        parts << informative_->text();
    if (details_ && !details_->toPlainText().trimmed().isEmpty())
        parts << details_->toPlainText();
    return parts.join(QStringLiteral("\n\n"));
}

void MessageDialog::setDetailedText(const QString& text) {
    if (text.isEmpty()) {
        if (details_)
            details_->clear();
        if (detailArea_)
            detailArea_->hide();
        reveal_->hide();
        return;
    }
    ensureDetailsArea();
    details_->setPlainText(translateErrorText(text));
    reveal_->show();
    if (copyButton_)
        copyButton_->show();
}

void MessageDialog::reject() {
    if (auto* cancel = button(QMessageBox::Cancel)) cancel->click();
    else QDialog::reject();
}

void MessageDialog::setVisible(bool visible) {
    if (!visible || isVisible()) {
        QDialog::setVisible(visible);
        return;
    }
    ensurePolished();
    if (footer_ && footer_->layout())
        footer_->layout()->activate();
    const auto* display = parentWidget() ? parentWidget()->screen() : QGuiApplication::primaryScreen();
    const auto available = display ? display->availableGeometry().size() : QSize(800, 600);
    const int footerWidth = footer_ ? footer_->sizeHint().width() : 0;
    const int maxWidth = qMax(466, available.width() - 48);
    const int width = qMin(maxWidth, qMax(466, qMax(layout()->minimumSize().width(), footerWidth)));
    body_->setMinimumWidth(width);
    const int paragraphWidth = qMax(200, width - 48);
    const int bodyHeight = text_->heightForWidth(paragraphWidth) + 26 +
        (informative_->isHidden() ? 0 : informative_->heightForWidth(paragraphWidth) + 8);
    body_->setFixedHeight(qBound(48, bodyHeight, qMax(120, available.height() / 2 - 80)));
    QPushButton* primary = nullptr;
    for (auto* candidate : buttons_->buttons()) {
        const auto role = buttons_->buttonRole(candidate);
        if (role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole)
            primary = qobject_cast<QPushButton*>(candidate);
    }
    if (!primary && defaultButton_ == button(QMessageBox::Close)) primary = defaultButton_;
    if (primary && !primary->property("messagePrimary").toBool()) {
        primary->setProperty("messagePrimary", true);
        if (primary->testAttribute(Qt::WA_WState_Polished)) {
            primary->style()->unpolish(primary);
            primary->style()->polish(primary);
        }
    }
    if (!defaultButton_) defaultButton_ = button(QMessageBox::Cancel);
    if (!defaultButton_) defaultButton_ = primary;
    if (defaultButton_) {
        defaultButton_->setDefault(true);
        defaultButton_->setFocus();
    }
    layout()->activate();
    QDialog::setVisible(true);
}

} // namespace quesail::ui
