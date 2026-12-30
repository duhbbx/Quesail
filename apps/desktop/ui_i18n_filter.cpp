#include "ui_i18n_filter.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QAbstractProxyModel>
#include <QAction>
#include <QActionEvent>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QGroupBox>
#include <QHeaderView>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMovie>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSet>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTextDocumentFragment>
#include <QTextEdit>
#include <QTreeView>
#include <QTreeWidget>
#include <QVariantList>
#include <QVector>
#include <QWidget>
#include <QWidgetAction>
#include <atomic>
#include <cstring>

namespace quesail::ui {
namespace {

constexpr int kI18nItemKeyRole = Qt::UserRole + 701;
constexpr int kI18nItemOutRole = Qt::UserRole + 702;
constexpr int kI18nItemTipKeyRole = Qt::UserRole + 703;
constexpr int kI18nItemTipOutRole = Qt::UserRole + 704;

bool containsCjk(const QString &text) {
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if ((u >= 0x3400 && u <= 0x9FFF) ||
            (u >= 0x3000 && u <= 0x303F) ||
            (u >= 0xFF00 && u <= 0xFFEF)) {
            return true;
        }
    }
    return false;
}

QString resolveTrackedTranslation(QObject *obj,
                                  const char *keyProp,
                                  const char *outProp,
                                  const QString &current,
                                  bool *changed) {
    *changed = false;
    if (!obj || current.isEmpty())
        return current;

    const QString storedKey = obj->property(keyProp).toString();
    const QString storedOut = obj->property(outProp).toString();

    QString sourceKey;
    if (!storedKey.isEmpty() &&
        ((std::strcmp(keyProp, "i18nKey") == 0 && !containsCjk(current)) ||
         current == storedOut || storedOut.isEmpty())) {
        sourceKey = storedKey;
    } else if (containsCjk(current)) {
        sourceKey = current;
        obj->setProperty(keyProp, sourceKey);
    } else {
        return current;
    }

    const QString translated = quesail::trText(sourceKey);
    obj->setProperty(outProp, translated);
    obj->setProperty("_qI18nTouched", true);
    if (translated != current) {
        *changed = true;
        return translated;
    }
    return current;
}

QString resolveTrackedListSlot(QObject *obj,
                               const char *keysProp,
                               const char *outsProp,
                               int index,
                               const QString &current,
                               bool *changed) {
    *changed = false;
    if (!obj || index < 0 || current.isEmpty())
        return current;

    QVariantList keys = obj->property(keysProp).toList();
    QVariantList outs = obj->property(outsProp).toList();
    while (keys.size() <= index)
        keys.append(QString());
    while (outs.size() <= index)
        outs.append(QString());

    const QString storedKey = keys.at(index).toString();
    const QString storedOut = outs.at(index).toString();

    QString sourceKey;
    if (!storedKey.isEmpty() && (current == storedOut || storedOut.isEmpty())) {
        sourceKey = storedKey;
    } else if (containsCjk(current)) {
        sourceKey = current;
        keys[index] = sourceKey;
    } else {
        return current;
    }

    const QString translated = quesail::trText(sourceKey);
    outs[index] = translated;
    obj->setProperty(keysProp, keys);
    obj->setProperty(outsProp, outs);
    obj->setProperty("_qI18nTouched", true);
    if (translated != current) {
        *changed = true;
        return translated;
    }
    return current;
}

inline void setItemRoleData(QListWidgetItem *item, int role, const QVariant &value) {
    if (item)
        item->setData(role, value);
}

inline void setItemRoleData(QStandardItem *item, int role, const QVariant &value) {
    if (item)
        item->setData(value, role);
}

template <typename ItemType>
void translateItemRole(ItemType *item,
                       int textRole,
                       int keyRole,
                       int outRole,
                       QWidget *owner) {
    if (!item)
        return;
    const QString current = item->data(textRole).toString();
    if (current.isEmpty())
        return;
    const QString storedKey = item->data(keyRole).toString();
    const QString storedOut = item->data(outRole).toString();
    QString sourceKey;
    if (!storedKey.isEmpty() && (current == storedOut || storedOut.isEmpty())) {
        sourceKey = storedKey;
    } else if (containsCjk(current)) {
        sourceKey = current;
        setItemRoleData(item, keyRole, sourceKey);
    } else {
        return;
    }
    const QString translated = quesail::trText(sourceKey);
    setItemRoleData(item, outRole, translated);
    if (owner)
        owner->setProperty("_qI18nTouched", true);
    if (translated != current)
        setItemRoleData(item, textRole, translated);
}

bool translateAction(QAction *action, QSet<QMenu *> *visitedMenus = nullptr) {
    if (!action || action->isSeparator() || action->property("i18nSkip").toBool())
        return false;

    bool changed = false;
    if (QMenu *sub = action->menu()) {
        if (!visitedMenus || !visitedMenus->contains(sub)) {
            if (visitedMenus)
                visitedMenus->insert(sub);
            const QString nextMenuTitle = resolveTrackedTranslation(
                sub->menuAction(), "i18nKey", "_qI18nMenuOut", sub->title(), &changed);
            bool subChanged = changed;
            if (changed) {
                sub->setTitle(nextMenuTitle);
                sub->menuAction()->setText(nextMenuTitle);
            }
            for (QAction *subAct : sub->actions())
                subChanged |= translateAction(subAct, visitedMenus);
            if (subChanged)
                sub->adjustSize();
            return subChanged;
        }
        return false;
    }

    bool anyChanged = false;
    const QString nextText = resolveTrackedTranslation(
        action, "i18nKey", "_qI18nActionOut", action->text(), &changed);
    if (changed) {
        action->setText(nextText);
        anyChanged = true;
    }

    const QString nextTip = resolveTrackedTranslation(
        action, "_qI18nTipKey", "_qI18nTipOut", action->toolTip(), &changed);
    if (changed) {
        action->setToolTip(nextTip);
        anyChanged = true;
    }
    return anyChanged;
}

void translateSingleWidget(QWidget *w) {
    if (!w || w->property("i18nSkip").toBool())
        return;

    bool changed = false;

    if (w->isWindow()) {
        const QString title = resolveTrackedTranslation(
            w, "_qI18nTitleKey", "_qI18nTitleOut", w->windowTitle(), &changed);
        if (changed)
            w->setWindowTitle(title);
    }

    if (!w->toolTip().isEmpty()) {
        const QString tip = resolveTrackedTranslation(
            w, "_qI18nTipKey", "_qI18nTipOut", w->toolTip(), &changed);
        if (changed)
            w->setToolTip(tip);
    }

    if (!w->statusTip().isEmpty()) {
        const QString status = resolveTrackedTranslation(
            w, "_qI18nStatusKey", "_qI18nStatusOut", w->statusTip(), &changed);
        if (changed)
            w->setStatusTip(status);
    }

    if (auto *label = qobject_cast<QLabel *>(w)) {
        const QString next = resolveTrackedTranslation(
            label, "_qI18nKey", "_qI18nOut", label->text(), &changed);
        if (changed) {
            label->setText(next);
            label->updateGeometry();
        }
    } else if (auto *btnBox = qobject_cast<QDialogButtonBox *>(w)) {
        auto standardSourceKey = [](QDialogButtonBox::StandardButton stdBtn, const QString &text) -> QString {
            const QString clean = QString(text).remove(QLatin1Char('&')).trimmed();
            switch (stdBtn) {
            case QDialogButtonBox::Ok:
                return (clean == QLatin1String("OK") || clean == QStringLiteral("好")) ? QStringLiteral("确定") : QString();
            case QDialogButtonBox::Cancel:
                return clean == QLatin1String("Cancel") ? QStringLiteral("取消") : QString();
            case QDialogButtonBox::Save:
                return clean == QLatin1String("Save") ? QStringLiteral("保存") : QString();
            case QDialogButtonBox::Discard:
                return (clean == QLatin1String("Discard") || clean == QLatin1String("Don't Save")) ? QStringLiteral("不保存") : QString();
            case QDialogButtonBox::Close:
                return clean == QLatin1String("Close") ? QStringLiteral("关闭") : QString();
            case QDialogButtonBox::Yes:
                return clean == QLatin1String("Yes") ? QStringLiteral("确认") : QString();
            case QDialogButtonBox::No:
                return clean == QLatin1String("No") ? QStringLiteral("否") : QString();
            case QDialogButtonBox::Apply:
                return clean == QLatin1String("Apply") ? QStringLiteral("应用") : QString();
            case QDialogButtonBox::Reset:
                return clean == QLatin1String("Reset") ? QStringLiteral("重置") : QString();
            default:
                return {};
            }
        };
        for (QAbstractButton *button : btnBox->buttons()) {
            if (!button || button->property("i18nSkip").toBool())
                continue;
            if (button->property("_qI18nKey").toString().isEmpty() && !containsCjk(button->text())) {
                const QString mapped = standardSourceKey(btnBox->standardButton(button), button->text());
                if (!mapped.isEmpty())
                    button->setProperty("_qI18nKey", mapped);
            }
            translateSingleWidget(button);
        }
    } else if (auto *btn = qobject_cast<QAbstractButton *>(w)) {
        const QString next = resolveTrackedTranslation(
            btn, "_qI18nKey", "_qI18nOut", btn->text(), &changed);
        if (changed) {
            btn->setText(next);
            btn->updateGeometry();
        }
    } else if (auto *box = qobject_cast<QGroupBox *>(w)) {
        const QString next = resolveTrackedTranslation(
            box, "_qI18nKey", "_qI18nOut", box->title(), &changed);
        if (changed) {
            box->setTitle(next);
            box->updateGeometry();
        }
    } else if (auto *spin = qobject_cast<QSpinBox *>(w)) {
        bool anySpinChanged = false;
        const QString nextSuffix = resolveTrackedTranslation(
            spin, "_qI18nSuffixKey", "_qI18nSuffixOut", spin->suffix(), &changed);
        if (changed) {
            spin->setSuffix(nextSuffix);
            anySpinChanged = true;
        }
        const QString nextPrefix = resolveTrackedTranslation(
            spin, "_qI18nPrefixKey", "_qI18nPrefixOut", spin->prefix(), &changed);
        if (changed) {
            spin->setPrefix(nextPrefix);
            anySpinChanged = true;
        }
        const QString nextSpecial = resolveTrackedTranslation(
            spin, "_qI18nSpecialKey", "_qI18nSpecialOut", spin->specialValueText(), &changed);
        if (changed) {
            spin->setSpecialValueText(nextSpecial);
            anySpinChanged = true;
        }
        if (anySpinChanged)
            spin->updateGeometry();
    } else if (auto *dspin = qobject_cast<QDoubleSpinBox *>(w)) {
        bool anySpinChanged = false;
        const QString nextSuffix = resolveTrackedTranslation(
            dspin, "_qI18nSuffixKey", "_qI18nSuffixOut", dspin->suffix(), &changed);
        if (changed) {
            dspin->setSuffix(nextSuffix);
            anySpinChanged = true;
        }
        const QString nextPrefix = resolveTrackedTranslation(
            dspin, "_qI18nPrefixKey", "_qI18nPrefixOut", dspin->prefix(), &changed);
        if (changed) {
            dspin->setPrefix(nextPrefix);
            anySpinChanged = true;
        }
        const QString nextSpecial = resolveTrackedTranslation(
            dspin, "_qI18nSpecialKey", "_qI18nSpecialOut", dspin->specialValueText(), &changed);
        if (changed) {
            dspin->setSpecialValueText(nextSpecial);
            anySpinChanged = true;
        }
        if (anySpinChanged)
            dspin->updateGeometry();
    } else if (auto *lineEdit = qobject_cast<QLineEdit *>(w)) {
        // Translate placeholder only; never touch user-entered text().
        const QString next = resolveTrackedTranslation(
            lineEdit, "_qI18nPlaceholderKey", "_qI18nPlaceholderOut", lineEdit->placeholderText(), &changed);
        if (changed)
            lineEdit->setPlaceholderText(next);
    } else if (auto *plainEdit = qobject_cast<QPlainTextEdit *>(w)) {
        // Translate placeholder only; never touch document text.
        const bool hidden = plainEdit->property("_qImePlaceholderHidden").toBool();
        const QString source = hidden ? plainEdit->property("_qImeSavedPlaceholder").toString()
                                      : plainEdit->placeholderText();
        const QString next = resolveTrackedTranslation(
            plainEdit, "_qI18nPlaceholderKey", "_qI18nPlaceholderOut", source, &changed);
        if (changed) {
            if (hidden)
                plainEdit->setProperty("_qImeSavedPlaceholder", next);
            else
                plainEdit->setPlaceholderText(next);
        }
    } else if (auto *textEdit = qobject_cast<QTextEdit *>(w)) {
        const bool hidden = textEdit->property("_qImePlaceholderHidden").toBool();
        const QString source = hidden ? textEdit->property("_qImeSavedPlaceholder").toString()
                                      : textEdit->placeholderText();
        const QString next = resolveTrackedTranslation(
            textEdit, "_qI18nPlaceholderKey", "_qI18nPlaceholderOut", source, &changed);
        if (changed) {
            if (hidden)
                textEdit->setProperty("_qImeSavedPlaceholder", next);
            else
                textEdit->setPlaceholderText(next);
        }
    } else if (auto *menu = qobject_cast<QMenu *>(w)) {
        QSet<QMenu *> visited;
        visited.insert(menu);
        bool menuChanged = false;
        const QString nextTitle = resolveTrackedTranslation(
            menu->menuAction(), "i18nKey", "_qI18nMenuOut", menu->title(), &changed);
        if (changed) {
            menu->setTitle(nextTitle);
            menuChanged = true;
        }
        for (QAction *act : menu->actions())
            menuChanged |= translateAction(act, &visited);
        if (menuChanged)
            menu->adjustSize();
    } else if (auto *tabs = qobject_cast<QTabWidget *>(w)) {
        if (tabs->inherits("WorkspaceTabs") || tabs->property("i18nSkipTabs").toBool())
            return;
        for (int i = 0; i < tabs->count(); ++i) {
            const QString nextText = resolveTrackedListSlot(
                tabs, "_qI18nTabKeys", "_qI18nTabOuts", i, tabs->tabText(i), &changed);
            if (changed)
                tabs->setTabText(i, nextText);
            const QString nextTip = resolveTrackedListSlot(
                tabs, "_qI18nTabTipKeys", "_qI18nTabTipOuts", i, tabs->tabToolTip(i), &changed);
            if (changed)
                tabs->setTabToolTip(i, nextTip);
        }
    } else if (auto *listWidget = qobject_cast<QListWidget *>(w)) {
        for (int i = 0; i < listWidget->count(); ++i) {
            if (QListWidgetItem *item = listWidget->item(i)) {
                translateItemRole(item, Qt::DisplayRole, kI18nItemKeyRole, kI18nItemOutRole, listWidget);
                translateItemRole(item, Qt::ToolTipRole, kI18nItemTipKeyRole, kI18nItemTipOutRole, listWidget);
            }
        }
    } else if (auto *table = qobject_cast<QTableWidget *>(w)) {
        for (int c = 0; c < table->columnCount(); ++c) {
            if (QTableWidgetItem *hdr = table->horizontalHeaderItem(c)) {
                const QString nextHdr = resolveTrackedListSlot(
                    table, "_qI18nTableHdrKeys", "_qI18nTableHdrOuts", c, hdr->text(), &changed);
                if (changed)
                    hdr->setText(nextHdr);
            }
        }
    } else if (auto *tree = qobject_cast<QTreeWidget *>(w)) {
        if (QTreeWidgetItem *hdr = tree->headerItem()) {
            for (int c = 0; c < tree->columnCount(); ++c) {
                const QString nextHdr = resolveTrackedListSlot(
                    tree, "_qI18nTreeHdrKeys", "_qI18nTreeHdrOuts", c, hdr->text(c), &changed);
                if (changed)
                    hdr->setText(c, nextHdr);
            }
        }
    } else if (auto *view = qobject_cast<QAbstractItemView *>(w)) {
        QAbstractItemModel *model = view->model();
        while (auto *proxy = qobject_cast<QAbstractProxyModel *>(model))
            model = proxy->sourceModel();
        if (auto *stdModel = qobject_cast<QStandardItemModel *>(model)) {
            for (int c = 0; c < stdModel->columnCount(); ++c) {
                if (QStandardItem *hdr = stdModel->horizontalHeaderItem(c)) {
                    translateItemRole(hdr, Qt::DisplayRole, kI18nItemKeyRole, kI18nItemOutRole, view);
                    translateItemRole(hdr, Qt::ToolTipRole, kI18nItemTipKeyRole, kI18nItemTipOutRole, view);
                }
            }
        }
        if (auto *tableView = qobject_cast<QTableView *>(view)) {
            if (tableView->horizontalHeader())
                tableView->horizontalHeader()->viewport()->update();
        } else if (auto *treeView = qobject_cast<QTreeView *>(view)) {
            if (treeView->header())
                treeView->header()->viewport()->update();
        }
        if (view->viewport())
            view->viewport()->update();
    } else if (auto *combo = qobject_cast<QComboBox *>(w)) {
        for (int i = 0; i < combo->count(); ++i) {
            const QString nextItem = resolveTrackedListSlot(
                combo, "_qI18nComboKeys", "_qI18nComboOuts", i, combo->itemText(i), &changed);
            if (changed)
                combo->setItemText(i, nextItem);
        }
    }
}

class UiAutoTranslator final : public QObject {
public:
    explicit UiAutoTranslator(QObject *parent = nullptr) : QObject(parent) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        const auto type = event->type();
        if (type == QEvent::LanguageChange && qobject_cast<QDialogButtonBox *>(watched))
            return true;
        if (type != QEvent::Polish && type != QEvent::Show &&
            type != QEvent::WindowTitleChange && type != QEvent::LayoutRequest) {
            return QObject::eventFilter(watched, event);
        }
        if ((type == QEvent::WindowTitleChange || type == QEvent::LayoutRequest) &&
            quesail::currentUiLanguage() == quesail::UiLanguage::ZhCn) {
            return QObject::eventFilter(watched, event);
        }

        auto *w = qobject_cast<QWidget *>(watched);
        if (!w)
            return QObject::eventFilter(watched, event);

        if (type == QEvent::WindowTitleChange || type == QEvent::LayoutRequest) {
            if (quesail::currentUiLanguage() == quesail::UiLanguage::ZhCn || reentrancyGuard_)
                return QObject::eventFilter(watched, event);
            reentrancyGuard_ = true;
            if (type == QEvent::WindowTitleChange) {
                translateSingleWidget(w);
            } else {
                auto checkChild = [&](QWidget *target) {
                    if (!target || target->property("i18nSkip").toBool())
                        return;
                    QString cur;
                    if (auto *lbl = qobject_cast<QLabel *>(target))
                        cur = lbl->text();
                    else if (auto *btn = qobject_cast<QAbstractButton *>(target))
                        cur = btn->text();
                    else
                        return;
                    if (cur != target->property("_qI18nChecked").toString()) {
                        target->setProperty("_qI18nChecked", cur);
                        if (containsCjk(cur)) {
                            translateSingleWidget(target);
                            if (auto *lbl = qobject_cast<QLabel *>(target))
                                target->setProperty("_qI18nChecked", lbl->text());
                            else if (auto *btn = qobject_cast<QAbstractButton *>(target))
                                target->setProperty("_qI18nChecked", btn->text());
                        }
                    }
                };
                checkChild(w);
                for (QObject *childObj : w->children()) {
                    if (auto *childWidget = qobject_cast<QWidget *>(childObj))
                        checkChild(childWidget);
                }
            }
            reentrancyGuard_ = false;
            return QObject::eventFilter(watched, event);
        }

        // Zero-overhead fast path when in native Simplified Chinese and widget has never been retranslated.
        if (quesail::currentUiLanguage() == quesail::UiLanguage::ZhCn &&
            !w->property("_qI18nTouched").toBool()) {
            return QObject::eventFilter(watched, event);
        }

        if (reentrancyGuard_)
            return QObject::eventFilter(watched, event);

        reentrancyGuard_ = true;
        if (type == QEvent::Show) {
            const quint64 gen = currentI18nGeneration();
            if (auto *menu = qobject_cast<QMenu *>(w)) {
                bool hasWidgetAction = false;
                for (QAction *act : menu->actions()) {
                    if (qobject_cast<QWidgetAction *>(act) != nullptr) {
                        hasWidgetAction = true;
                        break;
                    }
                }
                const bool staleGen = !menu->property("_qI18nGen").isValid() ||
                                      menu->property("_qI18nGen").toULongLong() != gen;
                if (hasWidgetAction && staleGen) {
                    retranslateWidgetTree(menu, false);
                    menu->setProperty("_qI18nGen", gen);
                } else {
                    translateSingleWidget(menu);
                    menu->setProperty("_qI18nGen", gen);
                }
            } else {
                const bool staleLazyPage = gen > 0 && w->property("_qI18nGen").toULongLong() != gen &&
                                           w->parentWidget() && w->parentWidget()->parentWidget() &&
                                           qobject_cast<QTabWidget *>(w->parentWidget()->parentWidget()) &&
                                           w->parentWidget()->parentWidget()->property("_quesailLazyRetranslateTabs").toBool();
                if (staleLazyPage || w->isWindow() || qobject_cast<QDialog *>(w)) {
                    retranslateWidgetTree(w, false);
                    w->setProperty("_qI18nGen", gen);
                } else {
                    translateSingleWidget(w);
                }
            }
        } else {
            translateSingleWidget(w);
        }
        reentrancyGuard_ = false;

        return QObject::eventFilter(watched, event);
    }

private:
    bool reentrancyGuard_ = false;
};

bool shouldEnableSelectableTipLabel(const QLabel *label) {
    if (!label)
        return false;
    if (label->textInteractionFlags() & Qt::TextSelectableByMouse)
        return false;
    if (label->property("nonSelectableTip").toBool() || label->buddy() != nullptr || label->movie() != nullptr)
        return false;
    if (label->testAttribute(Qt::WA_TransparentForMouseEvents) ||
        label->cursor().shape() == Qt::PointingHandCursor) {
        return false;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    if (!label->pixmap(Qt::ReturnByValue).isNull())
        return false;
#else
    if (const QPixmap *pm = label->pixmap(); pm && !pm->isNull())
        return false;
#endif
    for (QWidget *p = label->parentWidget(); p; p = p->parentWidget()) {
        if (qobject_cast<QAbstractButton *>(p) ||
            qobject_cast<QTabBar *>(p) ||
            qobject_cast<QMenu *>(p) ||
            qobject_cast<QHeaderView *>(p) ||
            qobject_cast<QAbstractItemView *>(p) ||
            p->objectName() == QLatin1String("hoverDetailsCard")) {
            return false;
        }
    }

    const QString sqlSeverity = label->property("sqlSeverity").toString();
    const QString level = label->property("level").toString();
    if (sqlSeverity.compare(QLatin1String("error"), Qt::CaseInsensitive) == 0 ||
        sqlSeverity.compare(QLatin1String("warning"), Qt::CaseInsensitive) == 0 ||
        level.compare(QLatin1String("error"), Qt::CaseInsensitive) == 0 ||
        level.compare(QLatin1String("warning"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    if (qobject_cast<QStatusBar *>(label->parentWidget()) != nullptr)
        return true;
    if (label->wordWrap())
        return true;

    static const QStringList kObjectNameKeywords{
        QStringLiteral("tip"),
        QStringLiteral("hint"),
        QStringLiteral("status"),
        QStringLiteral("warn"),
        QStringLiteral("error"),
        QStringLiteral("fail"),
        QStringLiteral("exception"),
        QStringLiteral("issue"),
        QStringLiteral("banner"),
        QStringLiteral("muted"),
        QStringLiteral("notice"),
        QStringLiteral("note"),
        QStringLiteral("help"),
        QStringLiteral("guide"),
        QStringLiteral("message"),
        QStringLiteral("msg"),
        QStringLiteral("info"),
        QStringLiteral("summary"),
        QStringLiteral("desc"),
        QStringLiteral("detail"),
        QStringLiteral("alert"),
        QStringLiteral("empty"),
        QStringLiteral("placeholder"),
        QStringLiteral("subtitle"),
        QStringLiteral("explanation"),
        QStringLiteral("reason"),
        QStringLiteral("prompt"),
        QStringLiteral("diagnostic"),
        QStringLiteral("feedback"),
        QStringLiteral("result"),
    };
    const QString objName = label->objectName();
    for (const QString &kw : kObjectNameKeywords) {
        if (objName.contains(kw, Qt::CaseInsensitive))
            return true;
    }

    const QString trimmedText = label->text().trimmed();
    if (trimmedText.isEmpty())
        return false;
    if (trimmedText.contains(QLatin1Char('\n')))
        return true;

    static const QStringList kErrorTerms{
        QString::fromUtf16(u"\x5931\x8d25"), // 失败
        QString::fromUtf16(u"\x9519\x8bef"), // 错误
        QString::fromUtf16(u"\x5f02\x5e38"), // 异常
        QString::fromUtf16(u"\x65e0\x6548"), // 无效
        QString::fromUtf16(u"\x65e0\x6cd5"), // 无法
        QString::fromUtf16(u"\x8d85\x65f6"), // 超时
        QString::fromUtf16(u"\x62d2\x7edd"), // 拒绝
        QStringLiteral("error"),
        QStringLiteral("failed"),
        QStringLiteral("exception"),
        QStringLiteral("denied"),
        QStringLiteral("timeout"),
        QStringLiteral("ORA-"),
        QStringLiteral("SQLSTATE"),
        QStringLiteral("errno"),
    };
    for (const QString &term : kErrorTerms) {
        if (trimmedText.contains(term, Qt::CaseInsensitive))
            return true;
    }

    if (trimmedText.size() >= 3 &&
        (trimmedText.at(2) == QLatin1Char(':') || trimmedText.at(2) == QChar(0xff1a))) {
        const char16_t c0 = trimmedText.at(0).unicode();
        const char16_t c1 = trimmedText.at(1).unicode();
        static constexpr char16_t kTipStems[][2] = {
            {0x63d0, 0x793a}, // 提示
            {0x6ce8, 0x610f}, // 注意
            {0x8bf4, 0x660e}, // 说明
            {0x8b66, 0x544a}, // 警告
            {0x9519, 0x8bef}, // 错误
            {0x5c31, 0x7eea}, // 就绪
        };
        for (const auto &stem : kTipStems) {
            if (c0 == stem[0] && c1 == stem[1])
                return true;
        }
    }

    static const QStringList kAsciiPrefixes{
        QStringLiteral("tip:"),
        QStringLiteral("hint:"),
        QStringLiteral("note:"),
        QStringLiteral("warning:"),
        QStringLiteral("error:"),
        QStringLiteral("info:"),
        QStringLiteral("ready:"),
    };
    for (const QString &prefix : kAsciiPrefixes) {
        if (trimmedText.startsWith(prefix, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

class SelectableTipLabelFilter final : public QObject {
public:
    explicit SelectableTipLabelFilter(QObject *parent = nullptr) : QObject(parent) {}

protected:
    static void ensureSelectable(QLabel *label) {
        if (label && shouldEnableSelectableTipLabel(label)) {
            label->setTextInteractionFlags(label->textInteractionFlags() |
                                           Qt::TextSelectableByMouse |
                                           Qt::TextSelectableByKeyboard);
        }
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        const QEvent::Type type = event->type();
        if (type == QEvent::Polish || type == QEvent::Show ||
            type == QEvent::MouseButtonPress || type == QEvent::ContextMenu) {
            if (auto *label = qobject_cast<QLabel *>(watched)) {
                if (type != QEvent::ContextMenu &&
                    (label->textInteractionFlags() & Qt::TextSelectableByMouse)) {
                    return QObject::eventFilter(watched, event);
                }
                ensureSelectable(label);
                if (type == QEvent::ContextMenu &&
                    label->contextMenuPolicy() == Qt::DefaultContextMenu &&
                    (label->textInteractionFlags() & Qt::TextSelectableByMouse)) {
                    const QString raw = label->text();
                    const bool isRich = label->textFormat() == Qt::RichText ||
                        (label->textFormat() == Qt::AutoText && Qt::mightBeRichText(raw));
                    const QString plain = isRich
                        ? QTextDocumentFragment::fromHtml(raw).toPlainText()
                        : raw;
                    if (!plain.trimmed().isEmpty()) {
                        QMenu menu(label);
                        menu.setObjectName(QStringLiteral("selectableLabelContextMenu"));
                        if (label->hasSelectedText()) {
                            auto *copySel = menu.addAction(quesail::trText(QStringLiteral("复制选中内容")));
                            QObject::connect(copySel, &QAction::triggered, label, [label] {
                                if (auto *cb = QApplication::clipboard())
                                    cb->setText(label->selectedText());
                            });
                        }
                        auto *copyAll = menu.addAction(quesail::trText(QStringLiteral("复制全部内容")));
                        QObject::connect(copyAll, &QAction::triggered, label, [plain] {
                            if (auto *cb = QApplication::clipboard())
                                cb->setText(plain);
                        });
                        auto *selectAll = menu.addAction(quesail::trText(QStringLiteral("全选")));
                        QObject::connect(selectAll, &QAction::triggered, label, [label, plainLen = plain.size()] {
                            label->setSelection(0, plainLen);
                        });
                        menu.exec(static_cast<QContextMenuEvent *>(event)->globalPos());
                        return true;
                    }
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

class ImePlaceholderFilter final : public QObject {
public:
    explicit ImePlaceholderFilter(QObject *parent = nullptr) : QObject(parent) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        const auto type = event->type();
        if (type != QEvent::InputMethod && type != QEvent::FocusOut)
            return QObject::eventFilter(watched, event);

        auto *target = watched;
        if (auto *widget = qobject_cast<QWidget *>(target)) {
            if (!qobject_cast<QPlainTextEdit *>(widget) && !qobject_cast<QTextEdit *>(widget)) {
                if (auto *parentWidget = widget->parentWidget();
                    qobject_cast<QPlainTextEdit *>(parentWidget) || qobject_cast<QTextEdit *>(parentWidget)) {
                    target = parentWidget;
                }
            }
        }
        if (auto *plainEdit = qobject_cast<QPlainTextEdit *>(target))
            syncPlaceholder(plainEdit, event);
        else if (auto *textEdit = qobject_cast<QTextEdit *>(target))
            syncPlaceholder(textEdit, event);
        return QObject::eventFilter(watched, event);
    }

private:
    template <typename EditT>
    static void syncPlaceholder(EditT *edit, QEvent *event) {
        if (event->type() == QEvent::InputMethod) {
            const auto *ime = static_cast<QInputMethodEvent *>(event);
            if (!ime->preeditString().isEmpty()) {
                if (!edit->property("_qImePlaceholderHidden").toBool() && !edit->placeholderText().isEmpty()) {
                    edit->setProperty("_qImeSavedPlaceholder", edit->placeholderText());
                    edit->setProperty("_qImePlaceholderHidden", true);
                    edit->setPlaceholderText(QString());
                }
                return;
            }
        }
        if (edit->property("_qImePlaceholderHidden").toBool()) {
            edit->setPlaceholderText(edit->property("_qImeSavedPlaceholder").toString());
            edit->setProperty("_qImeSavedPlaceholder", QVariant());
            edit->setProperty("_qImePlaceholderHidden", QVariant());
        }
    }
};

void installImePlaceholderFilter(QApplication *app) {
    if (!app || app->property("_quesailImePlaceholderFilterInstalled").toBool())
        return;
    app->setProperty("_quesailImePlaceholderFilterInstalled", true);
    app->installEventFilter(new ImePlaceholderFilter(app));
}

std::atomic<quint64> &i18nGenerationStorage() {
    static std::atomic<quint64> gen{0};
    return gen;
}

} // namespace

quint64 currentI18nGeneration() {
    return i18nGenerationStorage().load(std::memory_order_relaxed);
}

quint64 bumpI18nGeneration() {
    return i18nGenerationStorage().fetch_add(1, std::memory_order_relaxed) + 1;
}

void installUiAutoTranslator(QApplication *app) {
    if (!app)
        return;
    installSelectableTipLabelsFilter(app);
    installImePlaceholderFilter(app);
    if (app->property("_quesailUiAutoTranslatorInstalled").toBool())
        return;
    app->setProperty("_quesailUiAutoTranslatorInstalled", true);
    app->installEventFilter(new UiAutoTranslator(app));
}

void installSelectableTipLabelsFilter(QApplication *app) {
    if (!app)
        return;
    if (app->property("_quesailSelectableTipsInstalled").toBool())
        return;
    app->setProperty("_quesailSelectableTipsInstalled", true);
    app->installEventFilter(new SelectableTipLabelFilter(app));
}

void retranslateWidgetTree(QWidget *root, bool deferInactiveTabs) {
    if (!root)
        return;
    const bool suppressPaint = root->isWindow() && root->isVisible() && root->updatesEnabled();
    if (suppressPaint)
        root->setUpdatesEnabled(false);
    const auto restorePaint = qScopeGuard([root, suppressPaint] {
        if (suppressPaint && root)
            root->setUpdatesEnabled(true);
    });

    const quint64 gen = currentI18nGeneration();
    QSet<QMenu *> visitedMenus;
    QVector<QWidget *> visitedWidgets;
    QVector<QWidget *> queue;
    queue.reserve(128);
    visitedWidgets.reserve(128);
    queue.append(root);

    auto syncMenuBar = [&](QMenuBar *bar) {
        if (!bar)
            return;
        for (QAction *topAct : bar->actions()) {
            translateAction(topAct, &visitedMenus);
            if (topAct) {
                if (QMenu *sub = topAct->menu())
                    topAct->setText(sub->title());
                QActionEvent ev(QEvent::ActionChanged, topAct);
                QCoreApplication::sendEvent(bar, &ev);
            }
        }
        QEvent langEv(QEvent::LanguageChange);
        QCoreApplication::sendEvent(bar, &langEv);
    };
    if (auto *mw = qobject_cast<QMainWindow *>(root))
        syncMenuBar(mw->menuBar());
    else if (auto *bar = qobject_cast<QMenuBar *>(root))
        syncMenuBar(bar);

    for (int qi = 0; qi < queue.size(); ++qi) {
        QWidget *w = queue[qi];
        if (!w)
            continue;
        visitedWidgets.append(w);
        translateSingleWidget(w);
        if (auto *menu = qobject_cast<QMenu *>(w)) {
            visitedMenus.insert(menu);
        } else {
            for (QAction *act : w->actions())
                translateAction(act, &visitedMenus);
        }
        for (QObject *childObj : w->children()) {
            if (auto *act = qobject_cast<QAction *>(childObj))
                translateAction(act, &visitedMenus);
        }

        if (deferInactiveTabs) {
            if (auto *tw = qobject_cast<QTabWidget *>(w);
                tw && tw->property("_quesailLazyRetranslateTabs").toBool()) {
                for (QObject *childObj : tw->children()) {
                    if (auto *cw = qobject_cast<QWidget *>(childObj)) {
                        if (cw->inherits("QStackedWidget"))
                            continue;
                        queue.append(cw);
                    }
                }
                if (QWidget *activePage = tw->currentWidget()) {
                    activePage->setProperty("_qI18nGen", gen);
                    queue.append(activePage);
                }
                continue;
            }
        }

        for (QObject *childObj : w->children()) {
            if (auto *cw = qobject_cast<QWidget *>(childObj))
                queue.append(cw);
        }
    }

    QEvent langEv(QEvent::LanguageChange);
    for (QWidget *w : visitedWidgets) {
        if (w && !qobject_cast<QMenuBar *>(w) && !qobject_cast<QDialogButtonBox *>(w))
            QCoreApplication::sendEvent(w, &langEv);
    }
    if (!deferInactiveTabs)
        root->setProperty("_qI18nGen", gen);
}

void retranslateAllTopLevelWidgets(bool deferInactiveTabs) {
    for (QWidget *top : QApplication::topLevelWidgets())
        retranslateWidgetTree(top, deferInactiveTabs);
}

} // namespace quesail::ui
