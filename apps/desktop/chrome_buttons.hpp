#pragma once

#include "popup_surface.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quick_action_icons.hpp"
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVector>
#include <functional>
#include <optional>
#include <utility>

class QContextMenuEvent;
class QResizeEvent;
class QFrame;
class QGridLayout;
class QHBoxLayout;
class QMouseEvent;
class QPaintEvent;

namespace quesail::ui {

bool placeEditorHint(QWidget *hint, const QRect &caret, int gap);

class DiagnosticCard final : public PopupSurface {
public:
    struct ColumnPreview {
        QString name;
        QString type;
        QString comment;
        bool primaryKey = false;
    };
    struct ObjectPreview {
        QString title;
        QString comment;
        QString metaLine;
        QStringList primaryKey;
        QVector<ColumnPreview> columns;
        QString body;
        QString footer;
        QString copyText;
        std::function<void()> onLocate;
    };

private:
    QLabel *title_, *subtitle_, *meta_, *body_, *footer_;
    QFrame *tableFrame_ = nullptr;
    QGridLayout *tableLayout_ = nullptr;
    QWidget *fixBar_ = nullptr;
    QHBoxLayout *fixLayout_ = nullptr;
    QFrame *footerDivider_ = nullptr;
    QWidget *footerSpacer_ = nullptr;
    QToolButton *locateBtn_ = nullptr;
    QPushButton *copyBtn_ = nullptr;
    std::function<void()> locateCallback_;
    QTimer expiry_;
    QString fullMessage_;
    QString appliedThemeSig_;
    QString appliedTitleColor_;
    void clearTableLayout();
    void clearFixBar();

public:
    explicit DiagnosticCard(QWidget *owner);
    void applyCardTheme();
    void present(const QString &title, const QString &body, const QString &footer, bool error, const QRect &caret,
                 const QVector<QPair<QString, std::function<void()>>> &fixes = {},
                 std::function<void()> onLocate = {});
    void presentObject(const ObjectPreview &preview, const QRect &caret);
    void leaveEditor();

protected:
    bool event(QEvent *event) override;
    void changeEvent(QEvent *event) override;
};

QIcon databaseIcon(quesail::DatabaseKind kind);
QIcon connectionListIcon(quesail::DatabaseKind kind);

class EnlargedItemIconDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

protected:
    virtual void paintItemContents(QPainter *painter, const QStyle &style, const QStyleOptionViewItem &option,
                                   const QModelIndex &) const {
        style.drawControl(QStyle::CE_ItemViewItem, &option, painter, option.widget);
    }

    virtual QRect artworkRect(const QRect &decoration) const { return decoration.adjusted(-2, -2, 2, 2); }

    virtual int targetIconTextGap() const { return -1; }

    virtual QIcon artworkForPainting(const QStyleOptionViewItem &item, const QModelIndex &) const { return item.icon; }
};

QIcon decorateIconWithStatusBadge(const QIcon &baseIcon,
                                  quesail::CatalogObjectHealth health,
                                  bool disabled,
                                  const quesail::ThemeSpec &themeSpec);
QIcon decorateIconWithHealthBadge(const QIcon &baseIcon,
                                  quesail::CatalogObjectHealth health,
                                  const quesail::ThemeSpec &themeSpec);
QIcon objectIcon(const QString &kind, bool expandable = false);
void setActionIcon(QAction *action, QuickActionIcon icon);

template <class... Args> QAction *addIconAction(QMenu &menu, QuickActionIcon icon, Args &&...args) {
    auto *action = menu.addAction(std::forward<Args>(args)...);
    if (!action->text().isEmpty()) {
        action->setProperty("i18nKey", action->text());
        action->setText(quesail::trText(action->text()));
    }
    setActionIcon(action, icon);
    return action;
}

QMenu *addIconMenu(QMenu &menu, QuickActionIcon icon, const QString &title);
QString translateErrorText(const QString &text);
void setTextMenuIcons(QMenu &menu);
void setButtonIcon(QToolButton *button, QuickActionIcon icon, const QColor &foreground = {});

class Button : public QToolButton {
public:
    Button(const QString &text, const QString &name = {}, QWidget *parent = nullptr);
    Button(const QString &text, const QString &name, QuickActionIcon icon, QWidget *parent = nullptr);

    QSize sizeHint() const override;

protected:
    bool event(QEvent *event) override;
};

class CategoryList : public QListWidget {
public:
    explicit CategoryList(QWidget *parent = nullptr) : QListWidget(parent) {
        setSelectionMode(QAbstractItemView::SingleSelection);
        setUniformItemSizes(true);
        setProperty("categoryList", true);
    }
};

class TextInput : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
    using QLineEdit::addAction;

    void addAction(QAction *action, ActionPosition position);
    QAction *addAction(const QIcon &icon, ActionPosition position);

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void setLeadingIconFlag(bool hasLeading);
};

class MultiLineInput : public QPlainTextEdit {
public:
    explicit MultiLineInput(QWidget *parent = nullptr) : QPlainTextEdit(parent) {
        setProperty("multiLineInput", true);
    }
};

class DecimalInput : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
};

class NumberInput : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
};

class CheckBox : public QCheckBox {
public:
    using QCheckBox::QCheckBox;
};

class RadioButton : public QRadioButton {
public:
    using QRadioButton::QRadioButton;
};

class PushButton : public QPushButton {
public:
    explicit PushButton(QWidget *parent = nullptr) : QPushButton(parent) {
        setAttribute(Qt::WA_LayoutUsesWidgetRect, true);
    }
    explicit PushButton(const QString &text, QWidget *parent = nullptr) : QPushButton(text, parent) {
        setAttribute(Qt::WA_LayoutUsesWidgetRect, true);
    }
    PushButton(const QIcon &icon, const QString &text, QWidget *parent = nullptr)
        : QPushButton(icon, text, parent) {
        setAttribute(Qt::WA_LayoutUsesWidgetRect, true);
    }
};

class Dialog : public QDialog {
public:
    explicit Dialog(QWidget *parent = nullptr) : QDialog(parent) { setMinimumWidth(490); }
};

struct DatabaseErrorJumpTarget {
    int statementNumber = 0;
    int lineNumber = 0;
    std::function<void()> jump;
};

struct DatabaseErrorAction {
    QString label;
    QString subtitle;
    std::function<void()> trigger;
    bool primary = true;
};

class DatabaseErrorDialog final : public Dialog {
    QPlainTextEdit *details_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    QLabel *copiedHint_ = nullptr;
    QWidget *jumpBar_ = nullptr;
    QHBoxLayout *jumpLayout_ = nullptr;
    PushButton *locateButton_ = nullptr;
    PushButton *actionButton_ = nullptr;
    QPushButton *okButton_ = nullptr;
    std::function<void()> actionCallback_;
    QString appliedThemeSig_;
    QVector<DatabaseErrorJumpTarget> jumpTargets_;
    QHash<int, int> blockTargetIndex_;

    static QPixmap errorIcon();
    void applyErrorTheme();
    void clearJumpControls();
    void highlightMappedBlocks();
    void triggerJump(int targetIndex, bool closeDialog);
    int targetIndexAtViewportPos(const QPoint &pos) const;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;

public:
    explicit DatabaseErrorDialog(QWidget *parent);
    void setError(const QString &title, const QString &detail,
                  QVector<DatabaseErrorJumpTarget> jumpTargets = {},
                  std::optional<DatabaseErrorAction> action = std::nullopt);
};

enum class StatusTone { Normal, Muted, Info, Success, Warning, Error };

QString flattenSingleLineStatusText(const QString &raw);
void setStatusLabelTone(QLabel *label, const QString &tone);
void setStatusLabelTone(QLabel *label, StatusTone tone);
void setStatusLabelText(QLabel *label, const QString &text, StatusTone tone = StatusTone::Normal);
void setStatusLabelDetailSql(QLabel *label, const QString &sql);

class SingleLineStatusLabel : public QLabel {
public:
    explicit SingleLineStatusLabel(QWidget *parent = nullptr);
    explicit SingleLineStatusLabel(const QString &text, QWidget *parent = nullptr);

    void setStatus(const QString &text, StatusTone tone = StatusTone::Normal);
    void setError(const QString &text);
    void setWarning(const QString &text);
    void setSuccess(const QString &text);
    void setInfo(const QString &text);
    void setMuted(const QString &text);
    void setDetailSql(const QString &sql);
    QString detailSql() const;
    StatusTone statusTone() const;
    bool hasCopyAction() const;
    QRect copyButtonRect() const;

    bool hasHeightForWidth() const override { return false; }
    int heightForWidth(int) const override { return sizeHint().height(); }
    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;

protected:
    bool event(QEvent *e) override;
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;

private:
    int singleLineHeight() const;
    int availableTextWidth() const;
    bool isContentInteractive(const QString &raw, const QString &flat) const;
    void copyFullText();
    void openDetailDialog();
    QString detailSql_;
    bool pointerHandActive_ = false;
    bool copyHovered_ = false;
    bool copiedFlash_ = false;
    quint64 copyFlashSeq_ = 0;
};

class FormButtons : public QDialogButtonBox {
public:
    explicit FormButtons(QWidget *parent = nullptr) : QDialogButtonBox(Save | Cancel, parent) {
        button(Save)->setText("保存");
        button(Save)->setDefault(true);
        button(Save)->setProperty("primary", true);
        button(Cancel)->setText("取消");
    }
};

} // namespace quesail::ui
