// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_statement_gutter.hpp"

#include "editor.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include "quesail/ui_theme.hpp"

#include <QCursor>
#include <QPainter>
#include <QTextDocument>
#include <QToolTip>
#include <algorithm>
#include <exception>

namespace {

constexpr int kMaxGutterBytes = 512 * 1024;
constexpr int kMaxGutterStatements = 4096;
constexpr int kStatementMarkerWidth = 26;
constexpr qreal kPlayCenterX = 11.0;
constexpr qreal kPlayRadius = 6.5;
constexpr qreal kErrorCenterX = 25.0;
constexpr qreal kErrorRadius = 5.5;
constexpr int kPlayHitMinX = 2;
constexpr int kPlayHitMaxX = 19;
constexpr int kErrorHitMaxX = 33;

QVector<int> buildUtf16OffsetMap(const QByteArray &utf8) {
    QVector<int> map;
    map.resize(utf8.size() + 1);
    int utf16 = 0;
    for (int i = 0; i < utf8.size(); ++i) {
        const auto lead = static_cast<unsigned char>(utf8.at(i));
        map[i] = utf16;
        if ((lead & 0xc0) != 0x80)
            utf16 += lead >= 0xf0 ? 2 : 1;
    }
    map[utf8.size()] = utf16;
    return map;
}

int offsetAtByte(const QVector<int> &map, std::size_t bytePos) {
    if (map.isEmpty())
        return 0;
    const int idx = int(std::min<std::size_t>(bytePos, std::size_t(map.size() - 1)));
    return map.at(idx);
}

} // namespace

QPair<int, int> diagnosticVisualRange(const QTextDocument *doc, int begin, int end) {
    if (!doc)
        return {0, 0};
    const int maxDocPos = qMax(0, doc->characterCount() - 1);
    int b = qBound(0, begin, maxDocPos);
    const int e = qBound(0, end, maxDocPos);
    if (e <= b)
        return {b, b};
    const QTextBlock startBlock = doc->findBlock(b);
    const QTextBlock endBlock = doc->findBlock(e - 1);
    if (!startBlock.isValid() || !endBlock.isValid() || startBlock == endBlock)
        return {b, e};
    while (b < e && doc->characterAt(b).isSpace())
        ++b;
    if (b >= e) {
        const int clamped = qBound(0, begin, maxDocPos);
        return {clamped, clamped};
    }
    const QTextBlock anchorBlock = doc->findBlock(b);
    if (!anchorBlock.isValid())
        return {b, e};
    int lineEnd = qMin(e, anchorBlock.position() + anchorBlock.text().size());
    while (lineEnd > b && doc->characterAt(lineEnd - 1).isSpace())
        --lineEnd;
    if (lineEnd <= b)
        lineEnd = qMin(e, b + 1);
    return {b, lineEnd};
}

EditorStatementGutter::EditorStatementGutter(SqlEditor &editor)
    : QObject(&editor), editor_(editor) {
    refreshTimer_.setSingleShot(true);
    connect(&refreshTimer_, &QTimer::timeout, this, &EditorStatementGutter::refreshNow);
    connect(&editor_, &QPlainTextEdit::textChanged, this, [this] {
        anchorsDirty_ = true;
        if (isActive())
            scheduleRefresh(120);
    });
    connect(&editor_, &SqlEditor::highlightDialectChanged, this, &EditorStatementGutter::onContextChanged);
    connect(&editor_, &SqlEditor::sourceDocumentReplaced, this, [this] {
        rebindDocument();
        errors_.clear();
        anchorsDirty_ = true;
        onContextChanged();
    });
    connect(&editor_, &SqlEditor::largeDocumentChanged, this, [this](bool) {
        onContextChanged();
    });
    rebindDocument();
}

EditorStatementGutter::~EditorStatementGutter() {
    if (contentsChangeConn_)
        QObject::disconnect(contentsChangeConn_);
}

void EditorStatementGutter::rebindDocument() {
    if (contentsChangeConn_)
        QObject::disconnect(contentsChangeConn_);
    if (auto *doc = editor_.document()) {
        contentsChangeConn_ = connect(doc, &QTextDocument::contentsChange, this,
                                      &EditorStatementGutter::handleContentsChange);
    }
}

void EditorStatementGutter::setEnabled(bool enabled) {
    if (enabled_ == enabled)
        return;
    enabled_ = enabled;
    onContextChanged();
}

bool EditorStatementGutter::isActive() const {
    if (!enabled_ || editor_.largeDocument() || editor_.isJsonContext() ||
        editor_.isDebugGutterEnabled())
        return false;
    const auto kind = editor_.databaseKind();
    return !quesail::isCommandDatabase(kind) || quesail::isRedisFamily(kind);
}

int EditorStatementGutter::markerWidth() const {
    return isActive() ? kStatementMarkerWidth : 4;
}

void EditorStatementGutter::onContextChanged() {
    anchorsDirty_ = true;
    hoverLine_ = -1;
    hoverZone_ = HoverZone::None;
    editor_.updateMargins();
    if (isActive())
        refreshNow();
    else {
        refreshTimer_.stop();
        anchors_.clear();
        updateGutter();
    }
}

void EditorStatementGutter::scheduleRefresh(int delayMs) {
    if (!isActive())
        return;
    refreshTimer_.start(qMax(0, delayMs));
}

void EditorStatementGutter::refreshNow() {
    refreshTimer_.stop();
    anchors_.clear();
    anchorsDirty_ = false;
    if (!isActive()) {
        updateGutter();
        return;
    }
    auto *doc = editor_.document();
    if (!doc) {
        updateGutter();
        return;
    }
    if (quesail::isRedisFamily(editor_.databaseKind())) {
        if (doc->characterCount() <= kMaxGutterBytes) {
            for (QTextBlock blk = doc->begin(); blk.isValid(); blk = blk.next()) {
                const QString text = blk.text();
                const QString trimmed = text.trimmed();
                if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) ||
                    trimmed.startsWith(QStringLiteral("--")))
                    continue;
                int lead = 0;
                while (lead < text.size() && text.at(lead).isSpace())
                    ++lead;
                const int pos = blk.position() + lead;
                const int end = blk.position() + text.size();
                anchors_.insert(blk.blockNumber(), {pos, end, pos});
            }
        }
        updateGutter();
        return;
    }
    const QString snapshot = editor_.textSnapshot();
    if (snapshot.isEmpty() || snapshot.size() > kMaxGutterBytes) {
        updateGutter();
        return;
    }
    const QByteArray bytes = snapshot.toUtf8();
    if (bytes.size() > kMaxGutterBytes) {
        updateGutter();
        return;
    }
    const auto kind = editor_.databaseKind();
    const auto lexicalDialect = (kind == quesail::DatabaseKind::Unknown)
                                    ? quesail::sql::Dialect::PostgreSQL
                                    : quesail::scriptDialect(kind, editor_.serverVersions());
    const std::string_view sourceView(bytes.constData(), std::size_t(bytes.size()));
    std::vector<quesail::sql::StatementSpan> spans;
    try {
        spans = quesail::sql::splitStatements(sourceView, lexicalDialect,
                                                {std::size_t(kMaxGutterBytes), std::size_t(kMaxGutterStatements)});
    } catch (const std::exception &) {
        updateGutter();
        return;
    }
    if (spans.empty()) {
        updateGutter();
        return;
    }
    const QVector<int> offsets = buildUtf16OffsetMap(bytes);
    for (const auto &span : spans) {
        if (span.begin >= span.end || span.end > sourceView.size())
            continue;
        const std::string_view part = sourceView.substr(span.begin, span.end - span.begin);
        const auto stmtDialect = quesail::sql::statementLexicalDialect(lexicalDialect, span);
        std::size_t firstTokenByte = span.begin;
        bool hasNonComment = false;
        try {
            const auto lexed = quesail::sql::lex(part, stmtDialect);
            for (const auto &tok : lexed.tokens) {
                if (tok.kind != quesail::sql::TokenKind::Comment) {
                    firstTokenByte = span.begin + tok.begin;
                    hasNonComment = true;
                    break;
                }
            }
        } catch (const std::exception &) {
            continue;
        }
        if (!hasNonComment)
            continue;
        const int spanBeginUtf16 = offsetAtByte(offsets, span.begin);
        const int spanEndUtf16 = offsetAtByte(offsets, span.end);
        const int firstTokenUtf16 = offsetAtByte(offsets, firstTokenByte);
        const QTextBlock blk = doc->findBlock(firstTokenUtf16);
        if (!blk.isValid())
            continue;
        const int line = blk.blockNumber();
        if (!anchors_.contains(line))
            anchors_.insert(line, {spanBeginUtf16, spanEndUtf16, firstTokenUtf16});
    }
    updateGutter();
}

void EditorStatementGutter::handleContentsChange(int pos, int charsRemoved, int charsAdded) {
    if (charsRemoved <= 0 && charsAdded <= 0)
        return;
    if (errors_.isEmpty())
        return;
    const int editStart = qMax(0, pos);
    const int editEnd = editStart + qMax(1, charsAdded);
    bool changed = false;
    for (int i = int(errors_.size()) - 1; i >= 0; --i) {
        const auto &blk = errors_.at(i).block;
        if (!blk.isValid()) {
            errors_.removeAt(i);
            changed = true;
            continue;
        }
        const int bStart = blk.position();
        const int bEnd = bStart + blk.length();
        if (bStart < editEnd && bEnd >= editStart) {
            errors_.removeAt(i);
            changed = true;
        }
    }
    if (changed)
        updateGutter();
}

void EditorStatementGutter::pruneInvalidErrors() {
    for (int i = int(errors_.size()) - 1; i >= 0; --i) {
        if (!errors_.at(i).block.isValid())
            errors_.removeAt(i);
    }
}

void EditorStatementGutter::setExecutionError(int line, const QString &error) {
    auto *doc = editor_.document();
    if (!doc || line < 0)
        return;
    const QString cleaned = error.trimmed();
    if (cleaned.isEmpty()) {
        clearExecutionErrorAtLine(line);
        return;
    }
    const QTextBlock blk = doc->findBlockByNumber(line);
    if (!blk.isValid())
        return;
    pruneInvalidErrors();
    for (auto &mark : errors_) {
        if (mark.block == blk) {
            mark.error = cleaned;
            updateGutter();
            return;
        }
    }
    errors_.append({blk, cleaned});
    updateGutter();
}

void EditorStatementGutter::clearExecutionErrorAtLine(int line) {
    auto *doc = editor_.document();
    if (!doc || errors_.isEmpty())
        return;
    bool changed = false;
    for (int i = int(errors_.size()) - 1; i >= 0; --i) {
        if (!errors_.at(i).block.isValid() || errors_.at(i).block.blockNumber() == line) {
            errors_.removeAt(i);
            changed = true;
        }
    }
    if (changed)
        updateGutter();
}

void EditorStatementGutter::clearExecutionErrorsInRange(int startPos, int endPos) {
    if (errors_.isEmpty())
        return;
    bool changed = false;
    for (int i = int(errors_.size()) - 1; i >= 0; --i) {
        const auto &blk = errors_.at(i).block;
        if (!blk.isValid()) {
            errors_.removeAt(i);
            changed = true;
            continue;
        }
        const int bStart = blk.position();
        const int bEnd = bStart + blk.length();
        if (bStart <= endPos && bEnd >= startPos) {
            errors_.removeAt(i);
            changed = true;
        }
    }
    if (changed)
        updateGutter();
}

void EditorStatementGutter::clearExecutionErrors() {
    if (errors_.isEmpty())
        return;
    errors_.clear();
    updateGutter();
}

QString EditorStatementGutter::executionErrorAtLine(int line) const {
    if (line < 0)
        return {};
    for (const auto &mark : errors_) {
        if (mark.block.isValid() && mark.block.blockNumber() == line)
            return mark.error;
    }
    return {};
}

int EditorStatementGutter::resolveAnchorLineForRange(int startPos, int endPos) const {
    if (refreshTimer_.isActive() || anchorsDirty_)
        const_cast<EditorStatementGutter *>(this)->refreshNow();
    const int lo = qMax(0, startPos);
    const int hi = qMax(lo, endPos);
    int fallbackMatch = -1;
    for (auto it = anchors_.cbegin(); it != anchors_.cend(); ++it) {
        const auto &a = it.value();
        if (a.firstTokenUtf16 >= lo && a.firstTokenUtf16 <= hi)
            return it.key();
        if (fallbackMatch < 0 && a.spanBeginUtf16 <= hi && a.spanEndUtf16 >= lo)
            fallbackMatch = it.key();
    }
    if (fallbackMatch >= 0)
        return fallbackMatch;
    if (auto *doc = editor_.document()) {
        const QTextBlock blk = doc->findBlock(qBound(0, lo, qMax(0, doc->characterCount() - 1)));
        if (blk.isValid())
            return blk.blockNumber();
    }
    return 0;
}

QVector<int> EditorStatementGutter::anchorLines() const {
    QVector<int> out;
    out.reserve(anchors_.size());
    for (auto it = anchors_.cbegin(); it != anchors_.cend(); ++it)
        out.append(it.key());
    return out;
}

EditorStatementGutter::HoverZone EditorStatementGutter::hitZone(int line, int x) const {
    if (!isActive() || line < 0)
        return HoverZone::None;
    if (x >= kPlayHitMinX && x < kPlayHitMaxX && anchors_.contains(line))
        return HoverZone::Play;
    if (x >= kPlayHitMaxX && x <= kErrorHitMaxX && !executionErrorAtLine(line).isEmpty())
        return HoverZone::Error;
    return HoverZone::None;
}

void EditorStatementGutter::paint(QPainter &painter, const QTextBlock &block, int top,
                                  bool problem, bool warn, bool info, bool hint, bool safety) const {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const int line = block.blockNumber();
    const qreal cy = top + editor_.fontMetrics().height() / 2.0;
    const bool hasAnchor = anchors_.contains(line);
    const QString execErr = executionErrorAtLine(line);
    const bool hasExecErr = !execErr.isEmpty();

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (hasAnchor) {
        const bool hovered = (hoverLine_ == line && hoverZone_ == HoverZone::Play);
        QColor fill(c.success);
        fill.setAlpha(hovered ? (spec.isDark ? 68 : 48) : (spec.isDark ? 32 : 22));
        QColor stroke(c.success);
        stroke.setAlpha(hovered ? 255 : (spec.isDark ? 190 : 170));
        painter.setBrush(fill);
        painter.setPen(QPen(stroke, hovered ? 1.3 : 1.1));
        painter.drawEllipse(QPointF(kPlayCenterX, cy), kPlayRadius, kPlayRadius);

        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(c.success));
        const QPointF tri[] = {
            {kPlayCenterX - 1.7, cy - 3.2},
            {kPlayCenterX + 3.1, cy},
            {kPlayCenterX - 1.7, cy + 3.2}
        };
        painter.drawPolygon(tri, 3);
    }

    if (hasExecErr) {
        const bool hovered = (hoverLine_ == line && hoverZone_ == HoverZone::Error);
        if (hovered) {
            QColor halo(c.danger);
            halo.setAlpha(spec.isDark ? 75 : 55);
            painter.setPen(Qt::NoPen);
            painter.setBrush(halo);
            painter.drawEllipse(QPointF(kErrorCenterX, cy), kErrorRadius + 1.5, kErrorRadius + 1.5);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(c.danger));
        painter.drawEllipse(QPointF(kErrorCenterX, cy), kErrorRadius, kErrorRadius);

        const QColor crossColor(spec.isDark ? c.textPrimary : c.bgSurface);
        painter.setPen(QPen(crossColor, 1.5, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(QPointF(kErrorCenterX - 2.4, cy - 2.4), QPointF(kErrorCenterX + 2.4, cy + 2.4));
        painter.drawLine(QPointF(kErrorCenterX + 2.4, cy - 2.4), QPointF(kErrorCenterX - 2.4, cy + 2.4));
    } else if (problem || warn || info || hint) {
        const QColor color(problem ? ed.gutterErrorMarker
                                   : warn ? ed.gutterWarningMarker
                                          : info ? c.accent : c.textMuted);
        const qreal dotX = kErrorCenterX;
        painter.setPen(color);
        painter.setBrush(color);
        if (safety && !problem) {
            const QPointF tri[] = {{dotX, cy - 4.0}, {dotX - 4.0, cy + 3.0}, {dotX + 4.0, cy + 3.0}};
            painter.drawConvexPolygon(tri, 3);
        } else {
            painter.drawEllipse(QPointF(dotX, cy), 2.5, 2.5);
        }
    }

    painter.restore();
}

void EditorStatementGutter::handleHover(const QTextBlock &block, int x) {
    const int line = block.isValid() ? block.blockNumber() : -1;
    const HoverZone zone = hitZone(line, x);
    if (auto *g = editor_.sqlGutter())
        g->setCursor(zone != HoverZone::None ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (hoverLine_ != line || hoverZone_ != zone) {
        hoverLine_ = line;
        hoverZone_ = zone;
        updateGutter();
    }
}

void EditorStatementGutter::handleHoverLeft() {
    if (hoverLine_ != -1 || hoverZone_ != HoverZone::None) {
        hoverLine_ = -1;
        hoverZone_ = HoverZone::None;
        updateGutter();
    }
}

QString EditorStatementGutter::tooltipAt(const QTextBlock &block, int x) const {
    const int line = block.isValid() ? block.blockNumber() : -1;
    const HoverZone zone = hitZone(line, x);
    if (zone == HoverZone::Play) {
        const bool failed = !executionErrorAtLine(line).isEmpty();
        return failed ? quesail::trText(QStringLiteral("重新执行此语句"))
                      : quesail::trText(QStringLiteral("执行此语句"));
    }
    if (zone == HoverZone::Error) {
        const QString err = executionErrorAtLine(line);
        return quesail::trText(QStringLiteral("执行失败\n%1")).arg(err.left(320));
    }
    return {};
}

void EditorStatementGutter::handleClick(const QTextBlock &block, int x, Qt::KeyboardModifiers) {
    const int line = block.isValid() ? block.blockNumber() : -1;
    const HoverZone zone = hitZone(line, x);
    if (zone == HoverZone::Play) {
        const auto it = anchors_.constFind(line);
        if (it != anchors_.cend())
            emit editor_.statementRunRequested(it.value().firstTokenUtf16);
        return;
    }
    if (zone == HoverZone::Error) {
        const auto it = anchors_.constFind(line);
        if (it != anchors_.cend() && editor_.document()) {
            const int maxPos = qMax(0, editor_.document()->characterCount() - 1);
            editor_.centerRangeInViewport(it.value().spanBeginUtf16, qMin(it.value().spanEndUtf16, maxPos), true);
        }
        const QString tip = tooltipAt(block, x);
        if (!tip.isEmpty() && editor_.sqlGutter())
            QToolTip::showText(QCursor::pos(), tip, editor_.sqlGutter());
    }
}

void EditorStatementGutter::updateGutter() {
    if (auto *g = editor_.sqlGutter())
        g->update();
}

// --- SqlEditor forwarding & gutter hook implementations ---

int SqlEditor::markerWidth() const {
    if (debugGutter_)
        return 20;
    return statementGutter_ ? statementGutter_->markerWidth() : 4;
}

void SqlEditor::markerClickedAt(const QTextBlock &block, int x, Qt::KeyboardModifiers modifiers) {
    if (debugGutter_) {
        markerClicked(block, modifiers);
        return;
    }
    if (statementGutter_ && statementGutter_->isActive()) {
        statementGutter_->handleClick(block, x, modifiers);
        return;
    }
    markerClicked(block, modifiers);
}

QString SqlEditor::markerTooltipAt(const QTextBlock &block, int x) const {
    if (debugGutter_)
        return markerTooltip(block);
    if (statementGutter_ && statementGutter_->isActive())
        return statementGutter_->tooltipAt(block, x);
    return markerTooltip(block);
}

void SqlEditor::markerHovered(const QTextBlock &block, int x) {
    if (!debugGutter_ && statementGutter_ && statementGutter_->isActive())
        statementGutter_->handleHover(block, x);
}

void SqlEditor::markerHoverLeft() {
    if (statementGutter_)
        statementGutter_->handleHoverLeft();
}

void SqlEditor::setStatementGutterEnabled(bool enabled) {
    if (statementGutter_)
        statementGutter_->setEnabled(enabled);
}

bool SqlEditor::statementGutterEnabled() const {
    return statementGutter_ && statementGutter_->isEnabled();
}

void SqlEditor::setStatementExecutionError(int line, const QString &error) {
    if (statementGutter_)
        statementGutter_->setExecutionError(line, error);
}

void SqlEditor::clearStatementExecutionErrorAtLine(int line) {
    if (statementGutter_)
        statementGutter_->clearExecutionErrorAtLine(line);
}

void SqlEditor::clearStatementExecutionErrorsInRange(int startPos, int endPos) {
    if (statementGutter_)
        statementGutter_->clearExecutionErrorsInRange(startPos, endPos);
}

void SqlEditor::clearStatementExecutionErrors() {
    if (statementGutter_)
        statementGutter_->clearExecutionErrors();
}

int SqlEditor::resolveStatementAnchorLine(int startPos, int endPos) const {
    if (statementGutter_)
        return statementGutter_->resolveAnchorLineForRange(startPos, endPos);
    if (auto *doc = document()) {
        const auto blk = doc->findBlock(qBound(0, startPos, qMax(0, doc->characterCount() - 1)));
        return blk.isValid() ? blk.blockNumber() : 0;
    }
    return 0;
}

int SqlEditor::statementGutterAnchorCount() const {
    return statementGutter_ ? statementGutter_->anchorCount() : 0;
}

QVector<int> SqlEditor::statementGutterAnchorLines() const {
    return statementGutter_ ? statementGutter_->anchorLines() : QVector<int>{};
}

QString SqlEditor::statementExecutionErrorAtLine(int line) const {
    return statementGutter_ ? statementGutter_->executionErrorAtLine(line) : QString{};
}

void SqlEditor::refreshStatementGutterNow() {
    if (statementGutter_)
        statementGutter_->refreshNow();
}
