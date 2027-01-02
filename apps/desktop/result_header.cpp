#include "result_grid.hpp"
#include "result_profile_host.hpp"
#include "table_auto_fit.hpp"

#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"
#include <QAbstractItemDelegate>
#include <QAbstractItemModel>
#include <QCursor>
#include <QEvent>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QPainter>
#include <QPolygonF>
#include <QShowEvent>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QVector>
#include <cmath>

namespace quesail::ui {
namespace {

int measureHeaderTextWidth(const QFont& font, const QPaintDevice* device, const QString& text) {
    const QFontMetrics im(font, device);
    const QFontMetricsF fm(font, device);
    return qMax(im.horizontalAdvance(text),
                int(std::ceil(qMax(fm.horizontalAdvance(text), fm.boundingRect(text).width()))));
}

int resolvedMaxColumnWidth(const QTableView* grid, int explicitMaxWidth) {
    if (explicitMaxWidth > 0)
        return qBound(kMinMaxGridColumnWidth, explicitMaxWidth, kMaxMaxGridColumnWidth);
    const QVariant prop = grid ? grid->property("quesailMaxGridColumnWidth") : QVariant{};
    if (prop.isValid() && prop.toInt() > 0)
        return qBound(kMinMaxGridColumnWidth, prop.toInt(), kMaxMaxGridColumnWidth);
    return kDefaultMaxGridColumnWidth;
}

class ResultHeaderView final : public QHeaderView {
public:
    explicit ResultHeaderView(QWidget* parent = nullptr)
        : QHeaderView(Qt::Horizontal, parent) {
        setObjectName(QStringLiteral("resultHorizontalHeader"));
        setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        setHighlightSections(false);
        setTextElideMode(Qt::ElideRight);
        bindThemeRefresh(this, [this] { refreshLayout(); });
        QObject::connect(this, &QHeaderView::sortIndicatorChanged, this, [this](int, Qt::SortOrder) {
            ensureHeaderWidths();
        });
    }

    QFont primaryFont() const {
        QFont f = font();
        f.setWeight(QFont::Medium);
        return f;
    }

    QFont secondaryFont() const {
        QFont f = font();
        f.setWeight(QFont::Normal);
        if (f.pixelSize() > 0)
            f.setPixelSize(qMax(9, f.pixelSize() - 2));
        else if (f.pointSizeF() > 0.0)
            f.setPointSizeF(qMax<qreal>(8.0, f.pointSizeF() - 2.0));
        else
            f.setPixelSize(10);
        return f;
    }

    QSize sectionSizeFromContents(int logicalIndex) const override {
        const auto* m = model();
        if (!m || logicalIndex < 0 || logicalIndex >= m->columnCount())
            return QHeaderView::sectionSizeFromContents(logicalIndex);
        const QString raw = m->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString();
        const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const QFont pf = primaryFont();
        const QFont sf = secondaryFont();
        const QFontMetrics pfm(pf, this);
        const QFontMetrics sfm(sf, this);
        const int line0H = qMax(13, pfm.height() - 1);
        const int subH = qMax(11, sfm.height() - 2);
        const int h = lines.size() <= 1
            ? qMax(24, line0H + 6)
            : 2 + line0H + int(lines.size() - 1) * subH + 3;
        const int extraMiniH = hasMiniProfileAt(logicalIndex) ? 5 : 0;
        int textW = lines.isEmpty() ? 0 : measureHeaderTextWidth(pf, this, lines[0]);
        for (qsizetype i = 1; i < lines.size(); ++i)
            textW = qMax(textW, measureHeaderTextWidth(sf, this, lines[i]));
        const bool hasSort = isSortIndicatorShown() && sortIndicatorSection() == logicalIndex;
        const int paintPad = hasSort ? 27 : 14;
        const int widthPad = paintPad + 10;
        int targetWidth = qMax(48, textW + widthPad);
        if (!lines.isEmpty()) {
            // Ensure paintSection()'s QFontMetrics::elidedText never clips after HiDPI rounding.
            int guard = 0;
            while (guard < 24) {
                bool elided = pfm.elidedText(lines[0], Qt::ElideRight, targetWidth - paintPad) != lines[0];
                if (!elided) {
                    for (qsizetype i = 1; i < lines.size(); ++i) {
                        if (sfm.elidedText(lines[i], Qt::ElideRight, targetWidth - paintPad) != lines[i]) {
                            elided = true;
                            break;
                        }
                    }
                }
                if (!elided)
                    break;
                targetWidth += 2;
                guard += 2;
            }
        }
        return QSize(targetWidth, h + extraMiniH);
    }

    QSize sizeHint() const override {
        const QFontMetrics pfm(primaryFont(), this);
        int maxH = qMax(24, (pfm.height() - 1) + 6);
        const int limit = qMin(count(), 128);
        for (int i = 0; i < limit; ++i) {
            if (!isSectionHidden(i))
                maxH = qMax(maxH, sectionSizeFromContents(i).height());
        }
        return QSize(QHeaderView::sizeHint().width(), maxH);
    }

    void setModel(QAbstractItemModel* model) override {
        for (const auto& conn : modelConnections_)
            QObject::disconnect(conn);
        modelConnections_.clear();
        QHeaderView::setModel(model);
        if (model) {
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::modelReset, this, [this] {
                refreshLayout();
            }));
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::headerDataChanged, this,
                [this](Qt::Orientation orientation, int, int) {
                    if (orientation == Qt::Horizontal) {
                        refreshLayout();
                        ensureHeaderWidths();
                    }
                }));
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::columnsInserted, this, [this] {
                refreshLayout();
            }));
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::columnsRemoved, this, [this] {
                refreshLayout();
            }));
        }
        refreshLayout();
    }

    void ensureHeaderWidths(int explicitMaxWidth = -1) {
        if (adjustingWidths_)
            return;
        auto* table = qobject_cast<QTableView*>(parentWidget());
        const auto* m = model();
        if (!table || !m)
            return;
        const int maxWidth = resolvedMaxColumnWidth(table, explicitMaxWidth);
        const int colCount = m->columnCount();
        if (colCount <= 0)
            return;
        if (count() != colCount)
            doItemsLayout();
        adjustingWidths_ = true;
        const int cols = qMin(colCount, count());
        for (int col = 0; col < cols; ++col) {
            if (isSectionHidden(col))
                continue;
            const int target = qMin(maxWidth, sectionSizeFromContents(col).width());
            if (target > sectionSize(col))
                resizeSection(col, target);
        }
        adjustingWidths_ = false;
        if (!isVisible())
            pendingEnsureWidthsOnShow_ = true;
        refreshLayout();
    }

    void markEnsureWidthsOnShow() {
        pendingEnsureWidthsOnShow_ = true;
    }

protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override {
        if (!painter || !rect.isValid() || logicalIndex < 0)
            return;
        painter->save();
        const auto& colors = quesail::activeThemeSpec().colors;
        const bool hovered = sectionsClickable() && isEnabled() && underMouse() && viewport() &&
            rect.contains(viewport()->mapFromGlobal(QCursor::pos()));
        const QColor bg(hovered ? colors.bgHover : colors.bgPanelHeader);
        painter->fillRect(rect, bg);

        painter->setPen(QColor(colors.borderSubtle));
        painter->drawLine(rect.topRight(), rect.bottomRight());
        painter->setPen(QColor(colors.border));
        painter->drawLine(rect.bottomLeft(), rect.bottomRight());

        const auto* m = model();
        const QString raw = m ? m->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString() : QString{};
        const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const bool showSort = isSortIndicatorShown() && sortIndicatorSection() == logicalIndex;
        const QVariantMap miniProfile = miniProfileAt(logicalIndex);
        const bool showMiniBar = !miniProfile.isEmpty();
        const QRect textRect = rect.adjusted(7, 2, -(showSort ? 20 : 7), showMiniBar ? -7 : -2);

        if (!lines.isEmpty() && textRect.width() > 2 && textRect.height() > 2) {
            const QFont pf = primaryFont();
            const QFont sf = secondaryFont();
            const QFontMetrics pfm(pf, this);
            const QFontMetrics sfm(sf, this);
            const QColor primaryColor(colors.textPrimary);
            const QColor mutedColor(colors.textMuted);

            if (lines.size() == 1) {
                painter->setFont(pf);
                painter->setPen(primaryColor);
                const QString elided = pfm.elidedText(lines[0], Qt::ElideRight, textRect.width());
                painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elided);
            } else {
                const int line0H = qMax(13, pfm.height() - 1);
                const int subH = qMax(11, sfm.height() - 2);
                int y = textRect.top();
                painter->setFont(pf);
                painter->setPen(primaryColor);
                const QString line0 = pfm.elidedText(lines[0], Qt::ElideRight, textRect.width());
                painter->drawText(QRect(textRect.left(), y, textRect.width(), line0H),
                                  Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, line0);
                y += line0H;
                painter->setFont(sf);
                for (qsizetype i = 1; i < lines.size() && y < rect.bottom(); ++i) {
                    QColor subColor = mutedColor;
                    if (i >= 2)
                        subColor.setAlphaF(0.84);
                    painter->setPen(subColor);
                    const QString subLine = sfm.elidedText(lines[i], Qt::ElideRight, textRect.width());
                    painter->drawText(QRect(textRect.left(), y, textRect.width(), subH),
                                      Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, subLine);
                    y += subH;
                }
            }
        }

        if (showSort) {
            painter->setRenderHint(QPainter::Antialiasing, true);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(colors.textMuted));
            const qreal cx = rect.right() - 11.0;
            const qreal cy = rect.center().y() + 0.5;
            QPolygonF tri;
            if (sortIndicatorOrder() == Qt::AscendingOrder)
                tri << QPointF(cx, cy - 2.5) << QPointF(cx - 3.5, cy + 2.0) << QPointF(cx + 3.5, cy + 2.0);
            else
                tri << QPointF(cx - 3.5, cy - 2.0) << QPointF(cx + 3.5, cy - 2.0) << QPointF(cx, cy + 2.5);
            painter->drawPolygon(tri);
        }
        if (showMiniBar && rect.width() > 14 && rect.height() > 12) {
            const double validR = qBound(0.0, miniProfile.value(QStringLiteral("v")).toDouble(), 1.0);
            const double emptyR = qBound(0.0, miniProfile.value(QStringLiteral("e")).toDouble(), 1.0);
            const bool hasWarn = miniProfile.value(QStringLiteral("w")).toBool();
            const bool hasCrit = miniProfile.value(QStringLiteral("c")).toBool();
            const qreal barX = rect.left() + 5.0;
            const qreal barW = qMax<qreal>(4.0, rect.width() - (hasWarn || hasCrit ? 16.0 : 10.0));
            const qreal barY = rect.bottom() - 4.0;
            const qreal barH = 2.5;
            painter->setPen(Qt::NoPen);
            QColor nullBg(colors.danger);
            nullBg.setAlphaF(0.32);
            painter->setBrush(nullBg);
            painter->drawRect(QRectF(barX, barY, barW, barH));
            qreal cx = barX;
            if (validR > 0.0) {
                const qreal vw = barW * validR;
                painter->setBrush(QColor(colors.success));
                painter->drawRect(QRectF(cx, barY, vw, barH));
                cx += vw;
            }
            if (emptyR > 0.0) {
                const qreal ew = qMin(barW - (cx - barX), barW * emptyR);
                if (ew > 0.2) {
                    painter->setBrush(QColor(colors.warning));
                    painter->drawRect(QRectF(cx, barY, ew, barH));
                }
            }
            if (hasWarn || hasCrit) {
                painter->setRenderHint(QPainter::Antialiasing, true);
                painter->setBrush(QColor(hasCrit ? colors.danger : colors.warning));
                painter->drawEllipse(QPointF(rect.right() - 6.0, barY + barH / 2.0), 2.2, 2.2);
            }
        }
        painter->restore();
    }

    void showEvent(QShowEvent* event) override {
        QHeaderView::showEvent(event);
        if (pendingEnsureWidthsOnShow_) {
            pendingEnsureWidthsOnShow_ = false;
            ensureHeaderWidths();
        }
    }

    void changeEvent(QEvent* event) override {
        QHeaderView::changeEvent(event);
        if (!event)
            return;
        const auto type = event->type();
        if (type == QEvent::StyleChange || type == QEvent::FontChange || type == QEvent::Polish) {
            refreshLayout();
            ensureHeaderWidths();
        } else if (type == QEvent::PaletteChange || type == QEvent::LanguageChange) {
            refreshLayout();
        }
    }

public:
    void refreshLayout() {
        updateGeometries();
        emit geometriesChanged();
        if (viewport())
            viewport()->update();
    }

private:
    QVariantMap miniProfileAt(int logicalIndex) const {
        auto* table = qobject_cast<QTableView*>(parentWidget());
        if (!table || logicalIndex < 0)
            return {};
        const QVariantList list = table->property(kHeaderMiniProfilesProp).toList();
        if (logicalIndex >= int(list.size()))
            return {};
        return list.at(logicalIndex).toMap();
    }

    bool hasMiniProfileAt(int logicalIndex) const {
        return !miniProfileAt(logicalIndex).isEmpty();
    }

    QVector<QMetaObject::Connection> modelConnections_;
    bool adjustingWidths_ = false;
    bool pendingEnsureWidthsOnShow_ = false;
};

} // namespace

void installResultHeader(QTableView* grid) {
    if (!grid || dynamic_cast<ResultHeaderView*>(grid->horizontalHeader()))
        return;
    const auto* oldHeader = grid->horizontalHeader();
    const bool movable = oldHeader ? oldHeader->sectionsMovable() : true;
    const bool clickable = oldHeader ? oldHeader->sectionsClickable() : true;
    const bool stretchLast = oldHeader ? oldHeader->stretchLastSection() : false;
    const int defaultSize = oldHeader ? oldHeader->defaultSectionSize() : 155;
    const Qt::ContextMenuPolicy menuPolicy = oldHeader ? oldHeader->contextMenuPolicy() : Qt::CustomContextMenu;
    auto* header = new ResultHeaderView(grid);
    header->setSectionsMovable(movable);
    header->setSectionsClickable(clickable);
    header->setStretchLastSection(stretchLast);
    header->setDefaultSectionSize(defaultSize);
    header->setContextMenuPolicy(menuPolicy);
    grid->setHorizontalHeader(header);
}

void autoFitGridColumns(QTableView* grid, int maxColumnWidth, int minColumnWidth, int maxSampleRows) {
    if (!grid)
        return;
    const int maxWidth = qBound(kMinMaxGridColumnWidth, maxColumnWidth, kMaxMaxGridColumnWidth);
    const int minWidth = qBound(48, minColumnWidth, maxWidth);
    grid->setProperty("quesailMaxGridColumnWidth", maxWidth);
    const auto* model = grid->model();
    auto* header = grid->horizontalHeader();
    if (!model || !header)
        return;
    grid->ensurePolished();
    header->ensurePolished();
    const int colCount = model->columnCount();
    const int rowCount = model->rowCount();
    if (colCount <= 0)
        return;
    if (header->count() != colCount)
        header->doItemsLayout();
    const int sampleRows = qMin(rowCount, qMax(1, maxSampleRows));
    const QFontMetricsF cellFm(grid->font(), grid);
    QFont demiFont = header->font();
    demiFont.setWeight(QFont::DemiBold);
    const int iconExtra = qMax(20, (grid->iconSize().isValid() ? grid->iconSize().width() : 16) + 6);
    auto* rh = dynamic_cast<ResultHeaderView*>(header);
    for (int col = 0; col < colCount; ++col) {
        if (header->isSectionHidden(col))
            continue;
        int width = header->sectionSizeHint(col);
        const QString rawHeader = model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
        if (rh) {
            width = qMax(width, rh->sectionSizeFromContents(col).width());
        } else {
            const QStringList headerLines = rawHeader.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            int headerTextW = 0;
            for (const QString& line : headerLines) {
                headerTextW = qMax(headerTextW, measureHeaderTextWidth(header->font(), header, line));
                headerTextW = qMax(headerTextW, measureHeaderTextWidth(demiFont, header, line));
            }
            const bool hasSort = header->isSortIndicatorShown() && header->sortIndicatorSection() == col;
            const bool reserveSort = grid->isSortingEnabled() || hasSort;
            width = qMax(width, headerTextW + 26 + (reserveSort ? 14 : 0));
        }
        if (width >= maxWidth) {
            header->resizeSection(col, maxWidth);
            continue;
        }
        bool hasAnyCheck = false;
        bool allEmptyText = true;
        auto* colDelegate = grid->itemDelegateForColumn(col);
        QStyleOptionViewItem delOpt;
        if (colDelegate) {
            delOpt.font = grid->font();
            delOpt.widget = grid;
            delOpt.decorationSize = grid->iconSize().isValid() ? grid->iconSize() : QSize(16, 16);
        }
        for (int r = 0; r < sampleRows; ++r) {
            const QModelIndex idx = model->index(r, col);
            QString text = model->data(idx, Qt::DisplayRole).toString();
            const int nl = text.indexOf(QLatin1Char('\n'));
            if (nl >= 0)
                text.truncate(nl);
            if (text.size() > 200)
                text.truncate(200);
            const bool hasIcon = !model->data(idx, Qt::DecorationRole).isNull();
            const bool hasCheck = model->data(idx, Qt::CheckStateRole).isValid();
            if (hasCheck)
                hasAnyCheck = true;
            if (!text.isEmpty())
                allEmptyText = false;
            int cellW = text.isEmpty() ? 0 : (int(std::ceil(cellFm.horizontalAdvance(text))) + 22);
            if (hasIcon)
                cellW = (cellW > 0 ? cellW : 14) + iconExtra;
            if (hasCheck)
                cellW = (cellW > 0 ? cellW : 14) + (text.isEmpty() ? 28 : 24);
            if (colDelegate)
                cellW = qMax(cellW, colDelegate->sizeHint(delOpt, idx).width() + 4);
            if (cellW > 0)
                width = qMax(width, cellW);
            if (width >= maxWidth) {
                width = maxWidth;
                break;
            }
        }
        if (hasAnyCheck && allEmptyText && rawHeader.trimmed().size() <= 2)
            header->resizeSection(col, qBound(48, width, 72));
        else
            header->resizeSection(col, qBound(minWidth, width, maxWidth));
    }
    if (rh) {
        if (!rh->isVisible())
            rh->markEnsureWidthsOnShow();
        rh->refreshLayout();
    }
}

void installAdaptiveGridColumns(QTableView* grid, int maxColumnWidth, int minColumnWidth, int maxSampleRows) {
    if (!grid || !grid->model() || !grid->horizontalHeader())
        return;
    auto* header = grid->horizontalHeader();
    header->setMinimumSectionSize(qMin(44, minColumnWidth));
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setTextElideMode(Qt::ElideRight);
    grid->setProperty("quesailAutoFitMaxWidth", maxColumnWidth);
    grid->setProperty("quesailAutoFitMinWidth", minColumnWidth);
    grid->setProperty("_adaptiveMaxColWidth", maxColumnWidth);
    grid->setProperty("_adaptiveMinColWidth", minColumnWidth);
    grid->setProperty("_quesailAdaptiveStretchLast", true);
    grid->setProperty("_adaptiveInstalled", true);
    TableAutoFitOptions opts;
    opts.minColumnWidth = minColumnWidth;
    opts.maxColumnWidth = maxColumnWidth;
    opts.maxSampleRows = maxSampleRows;
    opts.respectUserResized = true;
    attachTableAutoFit(grid, opts);
    autoFitTableColumns(grid, opts);
}

void ensureGridHeaderColumnWidths(QTableView* grid, int maxColumnWidth) {
    if (!grid)
        return;
    const auto* model = grid->model();
    auto* header = grid->horizontalHeader();
    if (!model || !header)
        return;
    const int maxWidth = resolvedMaxColumnWidth(grid, maxColumnWidth);
    grid->setProperty("quesailMaxGridColumnWidth", maxWidth);
    grid->ensurePolished();
    header->ensurePolished();
    if (auto* rh = dynamic_cast<ResultHeaderView*>(header)) {
        rh->ensureHeaderWidths(maxWidth);
        return;
    }
    const int colCount = model->columnCount();
    if (colCount <= 0)
        return;
    if (header->count() != colCount)
        header->doItemsLayout();
    for (int col = 0; col < colCount; ++col) {
        if (header->isSectionHidden(col))
            continue;
        const QString rawHeader = model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
        const QStringList headerLines = rawHeader.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        int headerTextW = 0;
        for (const QString& line : headerLines)
            headerTextW = qMax(headerTextW, measureHeaderTextWidth(header->font(), header, line));
        const bool hasSort = header->isSortIndicatorShown() && header->sortIndicatorSection() == col;
        const int target = qMin(maxWidth, qMax(48, headerTextW + 24 + (hasSort ? 13 : 0)));
        if (target > header->sectionSize(col))
            header->resizeSection(col, target);
    }
}

} // namespace quesail::ui
