// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "grid_fk_peek.hpp"

#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QDateTime>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTableView>

namespace quesail::ui {
namespace {

constexpr const char *kFkPeekProperty = "_quesailGridFkPeek";

bool hasJumpModifier(Qt::KeyboardModifiers mods) {
#ifdef Q_OS_MACOS
    return mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::MetaModifier);
#else
    return mods.testFlag(Qt::ControlModifier);
#endif
}

bool isNullOrEmptyValue(const QVariant &val) {
    if (!val.isValid() || val.isNull())
        return true;
    const QString s = val.toString().trimmed();
    return s.isEmpty() || s.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0;
}

QPoint eventViewportPos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

QString unquoteIdentifier(QString raw) {
    raw = raw.trimmed();
    if (raw.size() >= 2) {
        const QChar first = raw.at(0);
        const QChar last = raw.at(int(raw.size()) - 1);
        if ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
            (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
            (first == QLatin1Char('[') && last == QLatin1Char(']'))) {
            return raw.mid(1, int(raw.size()) - 2).trimmed();
        }
    }
    return raw;
}

QPair<QString, QString> parseTableHint(const QString &hint, const QString &sqlText) {
    QString candidate = hint.trimmed();
    if (candidate.isEmpty() && !sqlText.isEmpty()) {
        static const QRegularExpression kFromRx(
            QStringLiteral("\\bFROM\\s+((?:[\"`\\[]?[A-Za-z0-9_$]+[\"`\\]]?\\.)?(?:[\"`\\[]?[A-Za-z0-9_$]+[\"`\\]]?\\.)?[\"`\\[]?[A-Za-z0-9_$]+[\"`\\]]?)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = kFromRx.match(sqlText);
        if (m.hasMatch())
            candidate = m.captured(1).trimmed();
    }
    if (candidate.isEmpty())
        return {};
    const QStringList parts = candidate.split(QLatin1Char('.'));
    if (parts.size() >= 2) {
        return {unquoteIdentifier(parts.at(int(parts.size()) - 2)),
                unquoteIdentifier(parts.at(int(parts.size()) - 1))};
    }
    return {QString(), unquoteIdentifier(parts.first())};
}

} // namespace

GridFkPeekController *GridFkPeekController::attach(QTableView *view, Config config) {
    if (!view)
        return nullptr;
    if (auto *existing = forView(view)) {
        existing->setConfig(std::move(config));
        return existing;
    }
    return new GridFkPeekController(view, std::move(config));
}

GridFkPeekController *GridFkPeekController::forView(const QTableView *view) {
    if (!view)
        return nullptr;
    return view->property(kFkPeekProperty).value<GridFkPeekController *>();
}

GridFkPeekController::GridFkPeekController(QTableView *view, Config config)
    : QObject(view), view_(view), config_(std::move(config)) {
    view->setProperty(kFkPeekProperty, QVariant::fromValue(this));
    view->setMouseTracking(true);
    if (QWidget *vp = view->viewport()) {
        vp->setMouseTracking(true);
        vp->installEventFilter(this);
    }
    view->installEventFilter(this);

    hoverTimer_.setSingleShot(true);
    closeGraceTimer_.setSingleShot(true);

    connect(&hoverTimer_, &QTimer::timeout, this, [this] {
        if (!view_ || !hoveredIndex_.isValid())
            return;
        if (QWidget *fw = QApplication::focusWidget(); fw && view_->viewport() && view_->viewport()->isAncestorOf(fw))
            return;
        showPopupForIndex(hoveredIndex_);
    });
    connect(&closeGraceTimer_, &QTimer::timeout, this, [this] {
        if (popup_ && popup_->underMouse())
            return;
        dismissPopup();
    });
    if (QScrollBar *vb = view->verticalScrollBar())
        connect(vb, &QScrollBar::valueChanged, this, &GridFkPeekController::dismissPopup);
    if (QScrollBar *hb = view->horizontalScrollBar())
        connect(hb, &QScrollBar::valueChanged, this, &GridFkPeekController::dismissPopup);
}

bool GridFkPeekController::eventFilter(QObject *watched, QEvent *event) {
    if (!view_ || !event)
        return QObject::eventFilter(watched, event);

    if (popup_ && watched == popup_) {
        if (event->type() == QEvent::Enter) {
            closeGraceTimer_.stop();
        } else if (event->type() == QEvent::Leave) {
            closeGraceTimer_.start(260);
        }
        return QObject::eventFilter(watched, event);
    }

    if (watched == view_->viewport()) {
        switch (event->type()) {
        case QEvent::MouseMove: {
            const auto *me = static_cast<QMouseEvent *>(event);
            const QPoint pos = eventViewportPos(me);
            const QModelIndex idx = view_->indexAt(pos);
            updateHoverCursor(pos, me->modifiers());
            if (idx != hoveredIndex_) {
                hoveredIndex_ = idx;
                hoverTimer_.stop();
                if (popup_ && popup_->isVisible())
                    closeGraceTimer_.start(260);
                if (idx.isValid() && config_.resolveTarget) {
                    const QVariant val = idx.data(Qt::EditRole).isValid()
                        ? idx.data(Qt::EditRole)
                        : idx.data(Qt::DisplayRole);
                    if (!isNullOrEmptyValue(val) && config_.resolveTarget(idx.column(), val).has_value())
                        hoverTimer_.start(qMax(150, config_.hoverDelayMs));
                }
            } else if (idx.isValid()) {
                closeGraceTimer_.stop();
            }
            break;
        }
        case QEvent::MouseButtonPress: {
            const auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton && hasJumpModifier(me->modifiers()) && config_.resolveTarget) {
                const QModelIndex idx = view_->indexAt(eventViewportPos(me));
                if (idx.isValid()) {
                    const QVariant val = idx.data(Qt::EditRole).isValid()
                        ? idx.data(Qt::EditRole)
                        : idx.data(Qt::DisplayRole);
                    if (!isNullOrEmptyValue(val) && config_.resolveTarget(idx.column(), val).has_value()) {
                        hoverTimer_.stop();
                        closeGraceTimer_.stop();
                        showPopupForIndex(idx);
                        return true;
                    }
                }
            }
            break;
        }
        case QEvent::Leave:
            hoverTimer_.stop();
            hoveredIndex_ = QPersistentModelIndex();
            if (pointingCursorActive_ && view_->viewport()) {
                view_->viewport()->unsetCursor();
                pointingCursorActive_ = false;
            }
            if (popup_ && popup_->isVisible())
                closeGraceTimer_.start(260);
            break;
        case QEvent::Wheel:
            hoverTimer_.stop();
            dismissPopup();
            break;
        default:
            break;
        }
    } else if (watched == view_) {
        if (event->type() == QEvent::KeyRelease && pointingCursorActive_ && view_->viewport()) {
            const auto *ke = static_cast<QKeyEvent *>(event);
            if (!hasJumpModifier(ke->modifiers())) {
                view_->viewport()->unsetCursor();
                pointingCursorActive_ = false;
            }
        } else if (event->type() == QEvent::Hide) {
            hoverTimer_.stop();
            dismissPopup();
        }
    }
    return QObject::eventFilter(watched, event);
}

void GridFkPeekController::updateHoverCursor(const QPoint &viewportPos, Qt::KeyboardModifiers mods) {
    if (!view_ || !view_->viewport())
        return;
    bool wantHand = false;
    if (hasJumpModifier(mods) && config_.resolveTarget) {
        const QModelIndex idx = view_->indexAt(viewportPos);
        if (idx.isValid()) {
            const QVariant val = idx.data(Qt::EditRole).isValid()
                ? idx.data(Qt::EditRole)
                : idx.data(Qt::DisplayRole);
            wantHand = !isNullOrEmptyValue(val) && config_.resolveTarget(idx.column(), val).has_value();
        }
    }
    if (wantHand && !pointingCursorActive_) {
        view_->viewport()->setCursor(Qt::PointingHandCursor);
        pointingCursorActive_ = true;
    } else if (!wantHand && pointingCursorActive_) {
        view_->viewport()->unsetCursor();
        pointingCursorActive_ = false;
    }
}

void GridFkPeekController::triggerPreviewAt(const QModelIndex &index) {
    hoverTimer_.stop();
    closeGraceTimer_.stop();
    if (index.isValid())
        showPopupForIndex(index);
}

void GridFkPeekController::showPopupForIndex(const QModelIndex &index) {
    if (!view_ || !index.isValid() || !config_.resolveTarget || !config_.profileProvider)
        return;
    const QVariant val = index.data(Qt::EditRole).isValid()
        ? index.data(Qt::EditRole)
        : index.data(Qt::DisplayRole);
    if (isNullOrEmptyValue(val))
        return;
    const auto target = config_.resolveTarget(index.column(), val);
    const auto profile = config_.profileProvider();
    if (!target.has_value() || !profile.has_value())
        return;

    dismissPopup();

    const QString key = makeCacheKey(*target, val);
    const auto cached = takeValidCache(key);

    auto *popup = new FkInlinePreviewPopup(
        *target,
        *profile,
        [this, key, target = *target, val, cached](const QString &, FkInlinePreviewPopup::FetchDoneCallback done) {
            if (cached.has_value()) {
                if (done)
                    done(cached->result, cached->error);
                return;
            }
            if (!config_.fetchRow) {
                if (done)
                    done({}, {});
                return;
            }
            config_.fetchRow(target, val, [this, key, done = std::move(done)](const quesail::QueryResult &res, const QString &err) {
                putCache(key, res, err);
                if (done)
                    done(res, err);
            });
        },
        [this, val](const quesail::FkJumpTarget &t) {
            if (config_.openInNewTab)
                config_.openInNewTab(t, val);
        },
        view_);
    popup_ = popup;
    popup->installEventFilter(this);

    const QRect cellRect = view_->visualRect(index);
    const QPoint anchor = view_->viewport()
        ? view_->viewport()->mapToGlobal(cellRect.bottomLeft() + QPoint(0, 4))
        : QCursor::pos();
    popup->popupAt(anchor);
}

void GridFkPeekController::dismissPopup() {
    closeGraceTimer_.stop();
    if (popup_) {
        popup_->close();
        popup_.clear();
    }
}

void GridFkPeekController::clearCache() {
    cache_.clear();
    cacheOrder_.clear();
}

QString GridFkPeekController::makeCacheKey(const quesail::FkJumpTarget &target, const QVariant &value) {
    return target.targetSchema + QLatin1Char('.') +
           target.targetTable + QLatin1Char('.') +
           target.targetColumn + QLatin1Char('=') +
           value.toString();
}

void GridFkPeekController::putCache(const QString &key, const quesail::QueryResult &result, const QString &error) {
    if (key.isEmpty())
        return;
    CacheEntry entry;
    entry.result = result;
    entry.error = error;
    entry.expiresAtMs = QDateTime::currentMSecsSinceEpoch() + qMax(1000, config_.cacheTtlMs);
    cache_.insert(key, std::move(entry));
    cacheOrder_.removeAll(key);
    cacheOrder_.append(key);
    const int limit = qMax(1, config_.maxCacheEntries);
    while (int(cacheOrder_.size()) > limit) {
        const QString oldest = cacheOrder_.takeFirst();
        cache_.remove(oldest);
    }
}

std::optional<GridFkPeekController::CacheEntry> GridFkPeekController::takeValidCache(const QString &key) {
    const auto it = cache_.constFind(key);
    if (it == cache_.constEnd())
        return std::nullopt;
    if (QDateTime::currentMSecsSinceEpoch() > it->expiresAtMs) {
        cache_.remove(key);
        cacheOrder_.removeAll(key);
        return std::nullopt;
    }
    cacheOrder_.removeAll(key);
    cacheOrder_.append(key);
    return it.value();
}

std::optional<quesail::FkJumpTarget> resolveQueryResultForeignKey(
    const quesail::MetadataSnapshotPtr &metadata,
    const QString &database,
    const QString &schema,
    const QString &sourceTableHint,
    const QString &sqlText,
    const QString &columnName,
    const QVariant &value,
    quesail::DatabaseKind dialect) {
    if (!metadata || columnName.trimmed().isEmpty() || isNullOrEmptyValue(value))
        return std::nullopt;
    const auto tablePair = parseTableHint(sourceTableHint, sqlText);
    const QString effectiveSchema = tablePair.first.isEmpty() ? schema : tablePair.first;
    const QString effectiveTable = tablePair.second;
    if (effectiveTable.isEmpty())
        return std::nullopt;

    for (const auto &obj : metadata->objects) {
        if (obj.kind.compare(QLatin1String("table"), Qt::CaseInsensitive) != 0)
            continue;
        if (obj.name.compare(effectiveTable, Qt::CaseInsensitive) != 0)
            continue;
        if (!database.isEmpty() && !obj.database.isEmpty() &&
            obj.database.compare(database, Qt::CaseInsensitive) != 0) {
            continue;
        }
        if (!effectiveSchema.isEmpty() && !obj.schema.isEmpty() &&
            obj.schema.compare(effectiveSchema, Qt::CaseInsensitive) != 0) {
            continue;
        }
        for (const auto &fk : obj.foreignKeys) {
            for (int i = 0; i < int(fk.columns.size()); ++i) {
                if (fk.columns.at(i).compare(columnName.trimmed(), Qt::CaseInsensitive) == 0) {
                    const QString refCol = (i < int(fk.refColumns.size()) && !fk.refColumns.at(i).isEmpty())
                        ? fk.refColumns.at(i)
                        : QStringLiteral("id");
                    quesail::TableDefinition td;
                    td.node.name = obj.name;
                    td.node.schema = obj.schema;
                    quesail::TableObject fkObj;
                    fkObj.kind = quesail::TableObjectKind::ForeignKey;
                    fkObj.name = fk.name;
                    fkObj.columns = QStringList{fk.columns.at(i)};
                    fkObj.referenceSchema = fk.refSchema;
                    fkObj.referenceTable = fk.refTable;
                    fkObj.referenceColumns = QStringList{refCol};
                    td.objects.append(fkObj);
                    const auto jumps = quesail::findOutgoingFkJumps(td, fk.columns.at(i), value, dialect);
                    if (!jumps.isEmpty())
                        return jumps.first();
                }
            }
        }
    }
    return std::nullopt;
}

namespace {
class QueryPaneFkPeekBackendHolder final : public QObject {
public:
    QueryPaneFkPeekBackendHolder(QWidget *owner, QueryPaneFkPeekBackend b)
        : QObject(owner), backend(std::move(b)) {
        setObjectName(QStringLiteral("_quesailQueryFkPeekBackend"));
    }
    QueryPaneFkPeekBackend backend;
};
} // namespace

void installQueryPaneFkPeekBackend(QWidget *queryPane, QueryPaneFkPeekBackend backend) {
    if (!queryPane)
        return;
    if (auto *existing = queryPane->findChild<QObject *>(
            QStringLiteral("_quesailQueryFkPeekBackend"), Qt::FindDirectChildrenOnly)) {
        static_cast<QueryPaneFkPeekBackendHolder *>(existing)->backend = std::move(backend);
        return;
    }
    new QueryPaneFkPeekBackendHolder(queryPane, std::move(backend));
}

std::optional<QueryPaneFkPeekBackend> queryPaneFkPeekBackend(const QWidget *queryPane) {
    if (!queryPane)
        return std::nullopt;
    if (auto *holder = queryPane->findChild<QObject *>(
            QStringLiteral("_quesailQueryFkPeekBackend"), Qt::FindDirectChildrenOnly)) {
        return static_cast<QueryPaneFkPeekBackendHolder *>(holder)->backend;
    }
    return std::nullopt;
}

} // namespace quesail::ui
