// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "batch_compile_controls.hpp"

#include "components.hpp"
#include "popup_surface.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScreen>
#include <QSet>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {

BatchCompileNamespaceCaps batchCompileNamespaceCapsForDriver(DatabaseKind driver) {
    using K = DatabaseKind;
    if (driver == K::Firebird || driver == K::Access || driver == K::SQLite)
        return {false, false};
    if (isInterSystems(driver))
        return {true, true};
    if (isMySqlFamily(driver) || isAnalyticalMySql(driver) ||
        driver == K::GoldenDb || driver == K::TdSql)
        return {true, false};
    const bool sparkCatalog = usesSparkObjectDialect(driver);
    const bool postgresDbCatalogJdbc =
        driver == K::GaussDb || driver == K::Kingbase || driver == K::UxDb;
    const bool schemaAtRoot = driver != K::Kylin && !sparkCatalog &&
        (usesSchemaAtConnection(driver) || isManualJdbc(driver) ||
         driver == K::DuckDb || driver == K::IvorySql) &&
        !hasGaussDatabaseNode(driver) &&
        driver != K::Snowflake && driver != K::DatabricksSql && !postgresDbCatalogJdbc;
    if (schemaAtRoot)
        return {false, true};
    const bool hasSchema = isSpanner(driver) || driver == K::KwDb || driver == K::Kylin ||
        sparkCatalog || usesNativePostgres(driver) || isTrinoFamily(driver) ||
        driver == K::SQLServer || hasGaussDatabaseNode(driver) || postgresDbCatalogJdbc ||
        driver == K::Snowflake || driver == K::DatabricksSql || isGenericJdbc(driver);
    return {true, hasSchema};
}

QString formatBatchCompileDiagnosticsBody(const CatalogNode &node,
                                          const QString &statusDisplay,
                                          const QString &sql,
                                          const QString &error,
                                          const QString &diagnostics) {
    QStringList sections;
    sections << trText(QStringLiteral("对象: %1 (%2)"))
                    .arg(node.name, trText(catalogObjectTypeName(node.kind)));
    if (!node.database.isEmpty())
        sections << trText(QStringLiteral("数据库: %1")).arg(node.database);
    if (!node.schema.isEmpty())
        sections << trText(QStringLiteral("Schema: %1")).arg(node.schema);
    sections << trText(QStringLiteral("状态: %1")).arg(statusDisplay);
    if (!sql.isEmpty())
        sections << trText(QStringLiteral("\n[编译 SQL]\n%1")).arg(sql);
    if (!error.isEmpty())
        sections << trText(QStringLiteral("\n[错误信息]\n%1")).arg(error);
    if (!diagnostics.isEmpty())
        sections << trText(QStringLiteral("\n[编译器诊断]\n%1")).arg(diagnostics);
    if (error.isEmpty() && diagnostics.isEmpty() && !node.detail.isEmpty())
        sections << trText(QStringLiteral("\n[对象详情]\n%1")).arg(node.detail);
    return sections.join(QLatin1Char('\n'));
}

QString batchCompileStatusDisplayText(const BatchCompileRow &row) {
    if (row.compiling)
        return trText(QStringLiteral("编译中"));
    if (row.attempted)
        return row.succeeded ? trText(QStringLiteral("编译成功")) : trText(QStringLiteral("编译失败"));
    const QString upper = row.status.trimmed().toUpper();
    if (row.health == CatalogObjectHealth::Invalid) {
        return upper.isEmpty() || upper == QLatin1String("INVALID")
            ? trText(QStringLiteral("无效"))
            : trText(QStringLiteral("无效 (%1)")).arg(upper);
    }
    if (row.health == CatalogObjectHealth::Warning) {
        return upper.isEmpty()
            ? trText(QStringLiteral("告警"))
            : trText(QStringLiteral("告警 (%1)")).arg(upper);
    }
    return trText(QStringLiteral("有效"));
}

QString batchCompileFirstLineSummary(const BatchCompileRow &row) {
    QString text = (!row.error.isEmpty() ? row.error : row.diagnostics).trimmed();
    if (!text.isEmpty()) {
        const int nl = text.indexOf(QLatin1Char('\n'));
        return nl >= 0 ? text.left(nl).trimmed() : text;
    }
    if (row.attempted && row.succeeded)
        return trText(QStringLiteral("编译通过"));
    return row.node.detail;
}

int batchCompileStatusSortRank(const BatchCompileRow &row) {
    if (row.compiling)
        return 3;
    if (row.attempted)
        return row.succeeded ? 4 : 0;
    if (row.health == CatalogObjectHealth::Invalid)
        return 1;
    if (row.health == CatalogObjectHealth::Warning)
        return 2;
    return 5;
}

void sortBatchCompileVisibleIndices(const QVector<BatchCompileRow> &rows,
                                    QVector<int> &visible,
                                    int matchedCount,
                                    int sortColumn,
                                    Qt::SortOrder sortOrder) {
    if (sortColumn < 0 || int(visible.size()) <= 1)
        return;
    const bool desc = (sortOrder == Qt::DescendingOrder);
    auto cmpStr = [desc](const QString &a, const QString &b) -> int {
        const int c = a.compare(b, Qt::CaseInsensitive);
        return desc ? -c : c;
    };
    auto less = [&](int ia, int ib) {
        const BatchCompileRow &a = rows.at(ia);
        const BatchCompileRow &b = rows.at(ib);
        int c = 0;
        switch (sortColumn) {
        case 0:
            c = cmpStr(a.node.name, b.node.name);
            break;
        case 1:
            c = cmpStr(trText(catalogObjectTypeName(a.node.kind)),
                       trText(catalogObjectTypeName(b.node.kind)));
            break;
        case 2:
            c = cmpStr(a.node.database, b.node.database);
            break;
        case 3:
            c = cmpStr(a.node.schema, b.node.schema);
            break;
        case 4: {
            const int ra = batchCompileStatusSortRank(a);
            const int rb = batchCompileStatusSortRank(b);
            c = (ra != rb) ? (desc ? (rb - ra) : (ra - rb))
                           : cmpStr(batchCompileStatusDisplayText(a), batchCompileStatusDisplayText(b));
            break;
        }
        case 5: {
            const bool ha = a.elapsedMs >= 0;
            const bool hb = b.elapsedMs >= 0;
            if (ha != hb)
                return ha;
            if (ha && a.elapsedMs != b.elapsedMs)
                return desc ? (a.elapsedMs > b.elapsedMs) : (a.elapsedMs < b.elapsedMs);
            break;
        }
        case 6:
            c = cmpStr(batchCompileFirstLineSummary(a), batchCompileFirstLineSummary(b));
            break;
        default:
            break;
        }
        if (c != 0)
            return c < 0;
        const int nc = a.node.name.compare(b.node.name, Qt::CaseInsensitive);
        if (nc != 0)
            return nc < 0;
        const int sc = a.node.schema.compare(b.node.schema, Qt::CaseInsensitive);
        return sc != 0 ? (sc < 0) : (ia < ib);
    };
    const int split = qBound(0, matchedCount, int(visible.size()));
    std::stable_sort(visible.begin(), visible.begin() + split, less);
    if (split < int(visible.size()))
        std::stable_sort(visible.begin() + split, visible.end(), less);
}

namespace {
constexpr int kClearIconSize = 16;

QPoint mouseEventPos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

QStringList dedupeKeepOrder(const QStringList &items) {
    QStringList out;
    QSet<QString> seen;
    for (const QString &raw : items) {
        const QString trimmed = raw.trimmed();
        const QString key = trimmed.toLower();
        if (trimmed.isEmpty() || seen.contains(key))
            continue;
        seen.insert(key);
        out << trimmed;
    }
    return out;
}
} // namespace

MultiSelectComboBox::MultiSelectComboBox(QWidget *parent)
    : QComboBox(parent),
      placeholderLabel_(trText(QStringLiteral("全部"))) {
    setEditable(false);
    setMouseTracking(true);
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    syncSummary();
}

MultiSelectComboBox::~MultiSelectComboBox() {
    if (popup_) {
        popup_->removeEventFilter(this);
        popup_->hide();
    }
}

void MultiSelectComboBox::setPlaceholderLabel(const QString &text) {
    placeholderLabel_ = text;
    syncSummary();
}

void MultiSelectComboBox::setOptions(const QStringList &items, bool preserveSelection) {
    const QStringList cleaned = dedupeKeepOrder(items);
    const QStringList previous = selected_;
    options_ = cleaned;

    QStringList nextSelected;
    if (preserveSelection && !previous.isEmpty()) {
        for (const QString &prev : previous) {
            for (const QString &opt : options_) {
                if (opt.compare(prev, Qt::CaseInsensitive) == 0) {
                    if (!nextSelected.contains(opt))
                        nextSelected << opt;
                    break;
                }
            }
        }
    }

    const bool changed = (nextSelected != selected_);
    selected_ = nextSelected;
    updateInternalComboItems();
    if (popup_)
        rebuildPopupList();
    syncSummary();
    if (changed)
        emit selectionChanged(selected_);
}

void MultiSelectComboBox::setSelectedValues(const QStringList &values) {
    const QStringList cleaned = dedupeKeepOrder(values);
    QStringList nextSelected;
    for (const QString &val : cleaned) {
        QString canonical;
        for (const QString &opt : options_) {
            if (opt.compare(val, Qt::CaseInsensitive) == 0) {
                canonical = opt;
                break;
            }
        }
        if (canonical.isEmpty()) {
            options_ << val;
            canonical = val;
        }
        if (!nextSelected.contains(canonical))
            nextSelected << canonical;
    }
    const bool changed = (nextSelected != selected_);
    selected_ = nextSelected;
    updateInternalComboItems();
    if (popup_)
        rebuildPopupList();
    syncSummary();
    if (changed)
        emit selectionChanged(selected_);
}

void MultiSelectComboBox::clearSelection() {
    if (selected_.isEmpty())
        return;
    selected_.clear();
    if (popup_)
        syncPopupCheckStates();
    syncSummary();
    emit selectionChanged(selected_);
}

void MultiSelectComboBox::updateInternalComboItems() {
    QSignalBlocker blocker(this);
    clear();
    for (const QString &opt : options_)
        addItem(opt, opt);
}

QString MultiSelectComboBox::displaySummaryText() const {
    if (selected_.isEmpty())
        return placeholderLabel_;
    if (selected_.size() == 1)
        return selected_.first();
    if (selected_.size() == 2)
        return selected_.join(QStringLiteral(", "));
    return trText(QStringLiteral("%1 等 %2 项"))
        .arg(selected_.first())
        .arg(int(selected_.size()));
}

void MultiSelectComboBox::syncSummary() {
    if (selected_.isEmpty())
        setToolTip(placeholderLabel_);
    else
        setToolTip(selected_.join(QStringLiteral(", ")));
    if (countLabel_) {
        countLabel_->setText(
            trText(QStringLiteral("已选 %1")).arg(int(selected_.size())));
    }
    update();
}

QRect MultiSelectComboBox::clearButtonRect() const {
    if (selected_.isEmpty() || !isEnabled())
        return {};
    QStyleOptionComboBox opt;
    initStyleOption(&opt);
    const QRect arrowRect = style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxArrow, this);
    const int rightEdge = arrowRect.isValid() ? arrowRect.left() - 2 : width() - 22;
    const int x = qMax(6, rightEdge - kClearIconSize);
    const int y = (height() - kClearIconSize) / 2;
    return QRect(x, y, kClearIconSize, kClearIconSize);
}

void MultiSelectComboBox::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QStylePainter painter(this);
    QStyleOptionComboBox opt;
    initStyleOption(&opt);
    opt.currentText.clear();
    painter.drawComplexControl(QStyle::CC_ComboBox, opt);

    const auto &c = activeThemeSpec().colors;
    QRect textRect = style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxEditField, this);
    const QRect clrRect = clearButtonRect();
    if (clrRect.isValid() && textRect.right() > clrRect.left() - 4)
        textRect.setRight(clrRect.left() - 4);
    textRect.adjust(4, 0, -2, 0);

    const QString summary = displaySummaryText();
    const QString elided = fontMetrics().elidedText(summary, Qt::ElideRight, qMax(0, textRect.width()));
    const QColor textColor = !isEnabled()
        ? QColor(c.textDisabled)
        : (selected_.isEmpty() ? QColor(c.textMuted) : QColor(c.textPrimary));
    painter.setPen(textColor);
    painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elided);

    if (clrRect.isValid()) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        if (clearHovered_) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(c.bgHover));
            painter.drawRoundedRect(clrRect, 3.0, 3.0);
        }
        QPen pen(clearHovered_ ? QColor(c.textPrimary) : QColor(c.textMuted), 1.4);
        pen.setCapStyle(Qt::RoundCap);
        painter.setPen(pen);
        const QRectF cross = QRectF(clrRect).adjusted(4.5, 4.5, -4.5, -4.5);
        painter.drawLine(cross.topLeft(), cross.bottomRight());
        painter.drawLine(cross.topRight(), cross.bottomLeft());
        painter.restore();
    }
}

void MultiSelectComboBox::mousePressEvent(QMouseEvent *event) {
    if (!isEnabled()) {
        event->ignore();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        const QPoint pos = mouseEventPos(event);
        if (!selected_.isEmpty() && clearButtonRect().contains(pos)) {
            clearHovered_ = false;
            clearSelection();
            event->accept();
            return;
        }
        if (popup_ && popup_->isVisible())
            hidePopup();
        else
            showPopup();
        event->accept();
        return;
    }
    QComboBox::mousePressEvent(event);
}

void MultiSelectComboBox::mouseMoveEvent(QMouseEvent *event) {
    const bool hovered = !selected_.isEmpty() && isEnabled() &&
                         clearButtonRect().contains(mouseEventPos(event));
    if (hovered != clearHovered_) {
        clearHovered_ = hovered;
        update();
    }
    QComboBox::mouseMoveEvent(event);
}

void MultiSelectComboBox::leaveEvent(QEvent *event) {
    if (clearHovered_) {
        clearHovered_ = false;
        update();
    }
    QComboBox::leaveEvent(event);
}

bool MultiSelectComboBox::eventFilter(QObject *watched, QEvent *event) {
    if (watched == popup_ && event->type() == QEvent::Hide) {
        update();
    } else if (listWidget_ && watched == listWidget_->viewport() &&
               event->type() == QEvent::MouseButtonPress) {
        toggledByCheckBoxInClick_ = false;
    }
    return QComboBox::eventFilter(watched, event);
}

void MultiSelectComboBox::ensurePopup() {
    if (popup_)
        return;
    popup_ = new PopupSurface(this, Qt::Popup);
    popup_->setObjectName(QStringLiteral("multiSelectPopup"));
    popup_->installEventFilter(this);

    auto *layout = new QVBoxLayout(popup_);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    filterInput_ = new TextInput(popup_);
    filterInput_->setObjectName(QStringLiteral("multiSelectFilterInput"));
    filterInput_->setPlaceholderText(trText(QStringLiteral("搜索 Schema")));
    filterInput_->setClearButtonEnabled(true);
    layout->addWidget(filterInput_);

    auto *bar = new QHBoxLayout;
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(6);
    selectAllBtn_ = new Button(trText(QStringLiteral("全选")), QStringLiteral("multiSelectSelectAll"), popup_);
    clearAllBtn_ = new Button(trText(QStringLiteral("清空")), QStringLiteral("multiSelectClear"), popup_);
    countLabel_ = new QLabel(popup_);
    countLabel_->setObjectName(QStringLiteral("muted"));
    bar->addWidget(selectAllBtn_);
    bar->addWidget(clearAllBtn_);
    bar->addStretch(1);
    bar->addWidget(countLabel_);
    layout->addLayout(bar);

    listWidget_ = new QListWidget(popup_);
    listWidget_->setObjectName(QStringLiteral("multiSelectList"));
    listWidget_->setUniformItemSizes(true);
    listWidget_->setFrameShape(QFrame::NoFrame);
    listWidget_->setMinimumHeight(140);
    listWidget_->setMaximumHeight(280);
    listWidget_->viewport()->installEventFilter(this);
    layout->addWidget(listWidget_, 1);

    connect(filterInput_, &QLineEdit::textChanged, this, &MultiSelectComboBox::applyPopupFilter);
    connect(selectAllBtn_, &QToolButton::clicked, this, [this] { setAllFilteredChecked(true); });
    connect(clearAllBtn_, &QToolButton::clicked, this, [this] { clearSelection(); });
    connect(listWidget_, &QListWidget::itemClicked, this, &MultiSelectComboBox::toggleItemChecked);
    connect(listWidget_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (syncingList_ || !item)
            return;
        toggledByCheckBoxInClick_ = true;
        const QString val = item->data(Qt::UserRole).toString();
        const bool checked = (item->checkState() == Qt::Checked);
        const bool already = selected_.contains(val);
        if (checked == already)
            return;
        if (checked)
            selected_ << val;
        else
            selected_.removeAll(val);
        syncSummary();
        emit selectionChanged(selected_);
    });

    rebuildPopupList();
    syncSummary();
}

void MultiSelectComboBox::rebuildPopupList() {
    if (!listWidget_)
        return;
    syncingList_ = true;
    listWidget_->clear();
    for (const QString &opt : options_) {
        auto *item = new QListWidgetItem(opt, listWidget_);
        item->setData(Qt::UserRole, opt);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(selected_.contains(opt) ? Qt::Checked : Qt::Unchecked);
    }
    syncingList_ = false;
    if (filterInput_)
        applyPopupFilter(filterInput_->text());
    syncSummary();
}

void MultiSelectComboBox::syncPopupCheckStates() {
    if (!listWidget_)
        return;
    syncingList_ = true;
    for (int i = 0; i < listWidget_->count(); ++i) {
        auto *item = listWidget_->item(i);
        const QString val = item->data(Qt::UserRole).toString();
        item->setCheckState(selected_.contains(val) ? Qt::Checked : Qt::Unchecked);
    }
    syncingList_ = false;
}

void MultiSelectComboBox::applyPopupFilter(const QString &filter) {
    if (!listWidget_)
        return;
    const QString needle = filter.trimmed();
    for (int i = 0; i < listWidget_->count(); ++i) {
        auto *item = listWidget_->item(i);
        const bool match = needle.isEmpty() ||
                           item->text().contains(needle, Qt::CaseInsensitive);
        item->setHidden(!match);
    }
}

void MultiSelectComboBox::setAllFilteredChecked(bool checked) {
    if (!listWidget_)
        return;
    bool changed = false;
    syncingList_ = true;
    for (int i = 0; i < listWidget_->count(); ++i) {
        auto *item = listWidget_->item(i);
        if (item->isHidden())
            continue;
        const QString val = item->data(Qt::UserRole).toString();
        item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        if (checked && !selected_.contains(val)) {
            selected_ << val;
            changed = true;
        } else if (!checked && selected_.contains(val)) {
            selected_.removeAll(val);
            changed = true;
        }
    }
    syncingList_ = false;
    syncSummary();
    if (changed)
        emit selectionChanged(selected_);
}

void MultiSelectComboBox::toggleItemChecked(QListWidgetItem *item) {
    if (!item || syncingList_)
        return;
    if (toggledByCheckBoxInClick_) {
        toggledByCheckBoxInClick_ = false;
        return;
    }
    item->setCheckState(item->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
    toggledByCheckBoxInClick_ = false;
}

void MultiSelectComboBox::showPopup() {
    if (!isEnabled())
        return;
    ensurePopup();
    if (filterInput_)
        filterInput_->clear();
    rebuildPopupList();

    const int popupW = qMax(width(), 240);
    const int rowH = qMax(24, fontMetrics().height() + 8);
    const int desiredListH = qBound(96, int(options_.size()) * rowH + 8, 280);
    listWidget_->setMinimumHeight(qMin(desiredListH, 180));
    listWidget_->setMaximumHeight(280);
    const int popupH = desiredListH + 82;
    popup_->resize(popupW, popupH);

    QPoint globalPos = mapToGlobal(QPoint(0, height() + 2));
    if (QScreen *screen = QGuiApplication::screenAt(globalPos)) {
        const QRect avail = screen->availableGeometry();
        if (globalPos.x() + popupW > avail.right())
            globalPos.setX(qMax(avail.left(), avail.right() - popupW));
        if (globalPos.y() + popupH > avail.bottom())
            globalPos.setY(qMax(avail.top(), mapToGlobal(QPoint(0, 0)).y() - popupH - 2));
    }
    popup_->move(globalPos);
    popup_->show();
    popup_->raise();
    if (filterInput_)
        filterInput_->setFocus();
}

void MultiSelectComboBox::hidePopup() {
    if (popup_)
        popup_->hide();
}

} // namespace quesail::ui
