#include "editor.hpp"
#include "components.hpp"
#include "editor_multi_edit.hpp"
#include "export_paths.hpp"
#include "favorite_queries_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/sql/client_line.hpp"
#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QImage>
#include <QInputDialog>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QtMath>
#include "message_dialog.hpp"
#include <QTextBlock>
#include <algorithm>

QString SqlEditor::selectedSqlOrAll() const {
    const auto cursor = textCursor();
    if (!cursor.hasSelection()) return toPlainText();
    // QTextCursor retains soft line breaks as U+2028. Match toPlainText()
    // so a leading -- comment cannot swallow the next line of a selection.
    auto text = cursor.selectedText();
    text.replace(QChar::ParagraphSeparator, '\n').replace(QChar::LineSeparator, '\n');
    return text;
}

void SqlEditor::indentLines(bool remove){transformLines(remove?1:0);}
void SqlEditor::toggleLineComment(){transformLines(2);}

bool SqlEditor::convertSelectionToInList(bool quoteAllStrings) {
    if (isReadOnly() || largeDocument_)
        return false;
    auto cursor = textCursor();
    if (!cursor.hasSelection())
        return false;
    QString selected = cursor.selectedText();
    selected.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    const QString formatted = quesail::formatDelimitedTextAsInList(selected, quoteAllStrings);
    if (formatted.isEmpty())
        return false;
    cursor.beginEditBlock();
    cursor.insertText(formatted);
    cursor.endEditBlock();
    setTextCursor(cursor);
    return true;
}

bool SqlEditor::renameSqlAliasAtCursor(const QString &newAlias) {
    if (isReadOnly() || largeDocument_)
        return false;
    const QString sql = toPlainText();
    const int pos = textCursor().position();
    quesail::sql::Dialect dialect = quesail::scriptDialect(diagnosticKind_, serverVersions_);
    if (diagnosticKind_ == quesail::DatabaseKind::Unknown) {
        switch (highlightDialect_) {
        case quesail::sql::compiler::Dialect::MySQL:
        case quesail::sql::compiler::Dialect::MariaDB:
        case quesail::sql::compiler::Dialect::TiDB:
        case quesail::sql::compiler::Dialect::OceanBase:
            dialect = quesail::sql::Dialect::MySQL;
            break;
        case quesail::sql::compiler::Dialect::Oracle:
        case quesail::sql::compiler::Dialect::Db2:
            dialect = quesail::sql::Dialect::Oracle;
            break;
        case quesail::sql::compiler::Dialect::SQLServer:
            dialect = quesail::sql::Dialect::SQLServer;
            break;
        default:
            dialect = quesail::sql::Dialect::PostgreSQL;
            break;
        }
    }
    const auto probe = quesail::renameSqlAliasInStatement(sql, pos, QStringLiteral("__quesail_alias_probe"), dialect);
    if (!probe.valid)
        return false;

    QString chosen = newAlias.trimmed();
    if (chosen.isEmpty()) {
        bool ok = false;
        chosen = QInputDialog::getText(
            this,
            QStringLiteral("重命名表别名"),
            quesail::trText(QStringLiteral("将当前语句中的别名 “%1” 重命名为")).arg(probe.oldAlias),
            QLineEdit::Normal,
            probe.oldAlias,
            &ok).trimmed();
        if (!ok || chosen.isEmpty() || chosen == probe.oldAlias)
            return false;
    }

    const auto result = quesail::renameSqlAliasInStatement(sql, pos, chosen, dialect);
    if (!result.valid || result.replacements <= 0 || result.rewrittenSql == sql)
        return false;

    auto cursor = textCursor();
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(result.rewrittenSql);
    cursor.endEditBlock();
    cursor.setPosition(qBound(0, pos, document()->characterCount() - 1));
    setTextCursor(cursor);
    return true;
}

void SqlEditor::transformLines(int operation){
    if(isReadOnly())return;
    auto cursor = textCursor();
    const int low = cursor.selectionStart(), high = cursor.selectionEnd();
    const auto first = document()->findBlock(low);
    auto last = document()->findBlock(high);
    if (high > low && high == last.position())
        last = last.previous();
    const int start = first.position(), end = last.position() + last.length() - 1;
    if (end - start > 4 * 1024 * 1024) {
        quesail::ui::MessageDialog::information(this, "SQL 编辑", "请缩小需要调整的行范围。");
        return;
    }
    QTextCursor range(first);
    range.setPosition(end, QTextCursor::KeepAnchor);
    const auto original = range.selectedText().replace(QChar::ParagraphSeparator, '\n');
    auto lines = original.split('\n', Qt::KeepEmptyParts);
    const bool mysql = operation == 2 &&
        quesail::scriptDialect(diagnosticKind_, serverVersions_) == quesail::sql::Dialect::MySQL;
    const auto markerWidth = [mysql](const QString &line, int pos) {
        if (mysql && line.at(pos) == '#') return 1;
        if (line.at(pos) != '-' || pos + 1 >= line.size() || line.at(pos + 1) != '-') return 0;
        if (mysql && pos + 2 < line.size() &&
            !quesail::sql::detail::mySqlCommentSeparator(line.at(pos + 2).unicode())) return 0;
        return 2;
    };
    bool uncomment = operation == 2, hasText = false;
    if (operation == 2) {
        for (const auto &line : lines) {
            int pos = 0;
            while (pos < line.size() && line.at(pos).isSpace()) ++pos;
            if (pos == line.size()) continue;
            hasText = true;
            if (!markerWidth(line, pos)) {
                uncomment = false;
                break;
            }
        }
        if (!hasText) return;
    }
    int mappedPosition=cursor.position(),offset=start;
    for(auto& line:lines){
        const int oldLength=line.size();int at=0,removed=0;QString added;
        if(operation==0)added=QString(indentWidth_,' ');
        else if(operation==1){if(line.startsWith('\t'))removed=1;else while(removed<indentWidth_ && removed<line.size() && line.at(removed)==' ')++removed;}
        else {
            while(at<line.size() && line.at(at).isSpace())++at;
            if(at<line.size()){
                if (uncomment) {
                    removed = markerWidth(line, at);
                    if (at + removed < line.size() && line.at(at + removed) == ' ') ++removed;
                } else added = "-- ";
            }
        }
        if(cursor.position()>=offset+at){
            const int distance=cursor.position()-(offset+at);
            mappedPosition+=added.size()-qMin(removed,distance);
        }
        line.replace(at,removed,added);offset+=oldLength+1;
    }
    const auto replacement = lines.join('\n');
    if (replacement == original)
        return;
    if (replacement.toUtf8().size() > 4 * 1024 * 1024) {
        quesail::ui::MessageDialog::information(this, "SQL 编辑", "请缩小需要调整的行范围。");
        return;
    }
    const bool selection=cursor.hasSelection(),backward=cursor.position()<cursor.anchor();
    cursor.beginEditBlock();cursor.setPosition(start);cursor.setPosition(end,QTextCursor::KeepAnchor);cursor.insertText(replacement);cursor.endEditBlock();
    if(selection){cursor.setPosition(backward?start+int(replacement.size()):start);cursor.setPosition(backward?start:start+int(replacement.size()),QTextCursor::KeepAnchor);}
    else {
        cursor.setPosition(qBound(0,mappedPosition,document()->characterCount()-1));
        if (operation == 2 && advanceCursorOnLineComment_) {
            const QTextBlock curBlock = cursor.block();
            const QTextBlock nextBlock = curBlock.next();
            if (nextBlock.isValid()) {
                const int col = cursor.position() - curBlock.position();
                const int targetCol = qMin(col, qMax(0, nextBlock.length() - 1));
                cursor.setPosition(nextBlock.position() + targetCol);
            }
        }
    }
    setTextCursor(cursor);
}

void SqlEditor::goToLine(){
    bool accepted=false;const int line=QInputDialog::getInt(this,"转到行","行号：",textCursor().blockNumber()+1,1,blockCount(),1,&accepted);
    if(!accepted)return;auto block=document()->findBlockByNumber(line-1);if(!block.isValid())return;setTextCursor(QTextCursor(block));ensureCursorVisible();setFocus();
}

QImage renderSqlCodeScreenshot(const QString &code, quesail::DatabaseKind kind, bool darkTheme) {
    constexpr int maxLines = 120;
    constexpr int maxChars = 16384;
    constexpr int maxLineChars = 140;
    QString normalized = code;
    normalized.replace("\r\n", "\n").replace('\r', '\n');
    bool truncated = false;
    if (normalized.size() > maxChars) {
        normalized.truncate(maxChars);
        truncated = true;
    }
    QStringList rawLines = normalized.split('\n', Qt::KeepEmptyParts);
    if (rawLines.size() > maxLines) {
        rawLines = rawLines.mid(0, maxLines);
        truncated = true;
    }
    for (auto &line : rawLines) {
        line.replace('\t', QStringLiteral("    "));
        if (line.size() > maxLineChars)
            line = line.left(maxLineChars - 1) + QStringLiteral("…");
    }
    if (truncated)
        rawLines << QStringLiteral("/* ... truncated ... */");
    if (rawLines.isEmpty())
        rawLines << QString();

    const QFont font = sqlTextFont();
    const QFontMetrics fm(font);
    const int lineH = qMax(18, fm.lineSpacing() + 3);
    const int gutterDigits = QString::number(rawLines.size()).size();
    const int gutterW = fm.horizontalAdvance(QString(gutterDigits + 2, QLatin1Char('0')));
    int maxCodeW = fm.horizontalAdvance(QStringLiteral("SELECT 1"));
    for (const auto &line : rawLines)
        maxCodeW = qMax(maxCodeW, fm.horizontalAdvance(line));

    QFont markFont = QApplication::instance() ? QApplication::font() : font;
    markFont.setPixelSize(11);
    markFont.setWeight(QFont::Medium);
    markFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.2);
    const QFontMetricsF markFm(markFont);
    const QString markText = QStringLiteral("Quesail@github");
    constexpr double iconSize = 13.0;
    constexpr double iconGap = 5.0;
    const double markTextW = markFm.horizontalAdvance(markText);

    const int padX = 22;
    const int padY = 18;
    const int headerH = 34;
    constexpr int footerH = 30;
    constexpr int codeBottomGap = 12;
    const int minMarkW = qCeil(markTextW + iconGap + iconSize) + padX * 2;
    const int cardW = qBound(qMax(320, minMarkW), padX * 2 + gutterW + 12 + maxCodeW, 1280);
    const int cardH = headerH + padY + rawLines.size() * lineH + codeBottomGap + footerH;
    const int margin = 18;
    const int imgW = cardW + margin * 2;
    const int imgH = cardH + margin * 2;
    constexpr qreal dpr = 2.0;

    QImage image(QSize(qRound(imgW * dpr), qRound(imgH * dpr)), QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);

    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const QColor backdrop(darkTheme ? "#0f172a" : "#e8eef5");
    const QColor cardBg(darkTheme ? "#1e293b" : "#ffffff");
    const QColor cardBorder(darkTheme ? "#334155" : "#cfdbe8");
    const QColor headerBg(darkTheme ? "#162032" : "#f6f9fc");
    const QColor lineNumColor(darkTheme ? "#64748b" : "#94a3b8");
    const QColor defaultText(darkTheme ? "#e2e8f0" : "#1e293b");

    p.fillRect(QRectF(0, 0, imgW, imgH), backdrop);
    const QRectF cardRect(margin, margin, cardW, cardH);
    QPainterPath cardPath;
    cardPath.addRoundedRect(cardRect, 10, 10);
    p.fillPath(cardPath, cardBg);
    p.setClipPath(cardPath);
    p.fillRect(QRectF(margin, margin, cardW, headerH), headerBg);
    p.setClipping(false);
    p.setPen(QPen(cardBorder, 1.0));
    p.drawPath(cardPath);

    const double dotY = margin + headerH / 2.0;
    const QColor dots[] = {QColor("#ef4444"), QColor("#f59e0b"), QColor("#10b981")};
    for (int i = 0; i < 3; ++i) {
        p.setPen(Qt::NoPen);
        p.setBrush(dots[i]);
        p.drawEllipse(QPointF(margin + 18 + i * 16, dotY), 5.0, 5.0);
    }

    p.setFont(font);
    SqlHighlightState inComment;
    int y = margin + headerH + padY + fm.ascent();
    for (int i = 0; i < rawLines.size(); ++i) {
        const QString &line = rawLines.at(i);
        p.setPen(lineNumColor);
        p.drawText(QRectF(margin + padX, y - fm.ascent(), gutterW - 8, lineH),
                   Qt::AlignRight | Qt::AlignVCenter, QString::number(i + 1));

        QVector<QColor> charColors(line.size(), defaultText);
        inComment = applySqlBlockColors(line, kind, inComment, [&](int start, int length, const QColor &c) {
            for (int k = qMax(0, start); k < qMin(line.size(), start + length); ++k)
                charColors[k] = c;
        });

        double x = margin + padX + gutterW + 10;
        int runStart = 0;
        while (runStart < line.size()) {
            int runEnd = runStart + 1;
            while (runEnd < line.size() && charColors[runEnd] == charColors[runStart])
                ++runEnd;
            const QString seg = line.mid(runStart, runEnd - runStart);
            p.setPen(charColors[runStart]);
            p.drawText(QPointF(x, y), seg);
            x += fm.horizontalAdvance(seg);
            runStart = runEnd;
        }
        y += lineH;
    }

    const double footerTop = margin + cardH - footerH;
    QColor divider = cardBorder;
    divider.setAlphaF(darkTheme ? 0.55 : 0.65);
    p.setPen(QPen(divider, 1.0));
    p.drawLine(QPointF(margin + padX, footerTop), QPointF(margin + cardW - padX, footerTop));

    QColor markColor = defaultText;
    markColor.setAlphaF(darkTheme ? 0.52 : 0.46);
    const double markX = margin + padX;
    p.setFont(markFont);
    p.setPen(markColor);
    p.drawText(QRectF(markX, footerTop, markTextW + 4.0, footerH),
               Qt::AlignLeft | Qt::AlignVCenter, markText);

    const QImage githubRaw(QStringLiteral(":/action-icons/github.png"));
    if (!githubRaw.isNull()) {
        const int px = qRound(iconSize * dpr);
        QImage tinted = githubRaw.scaled(px, px, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                 .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        {
            QPainter ip(&tinted);
            ip.setCompositionMode(QPainter::CompositionMode_SourceIn);
            ip.fillRect(tinted.rect(), markColor);
        }
        tinted.setDevicePixelRatio(dpr);
        const double iconX = markX + markTextW + iconGap;
        const double iconY = footerTop + (footerH - iconSize) / 2.0;
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(QPointF(iconX, iconY), tinted);
    }
    return image;
}

void SqlEditor::copyCodeScreenshot() {
    const QString code = selectedSqlOrAll();
    if (code.trimmed().isEmpty())
        return;
    const bool dark = QApplication::instance() &&
        QApplication::palette().color(QPalette::Window).lightness() < 128;
    const QImage image = renderSqlCodeScreenshot(code, diagnosticKind_, dark);
    if (!image.isNull())
        QApplication::clipboard()->setImage(image);
}

void SqlEditor::saveCodeScreenshot() {
    const QString code = selectedSqlOrAll();
    if (code.trimmed().isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, "保存代码截图", quesail::ui::defaultSaveFilePath(this, QStringLiteral("query.png")), "PNG 图片 (*.png)");
    if (path.isEmpty())
        return;
    const bool dark = QApplication::instance() &&
        QApplication::palette().color(QPalette::Window).lightness() < 128;
    const QImage image = renderSqlCodeScreenshot(code, diagnosticKind_, dark);
    if (!image.save(path, "PNG"))
        quesail::ui::MessageDialog::warning(this, "保存失败", "无法写入代码截图文件。");
}

QVector<QVector<int>> computeIndentGuideColumns(const QString &text, int indentWidth) {
    const int step = qBound(1, indentWidth, 16);
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    const int n = lines.size();
    QVector<int> rawIndent(n, 0);
    QVector<bool> isBlank(n, true);

    for (int i = 0; i < n; ++i) {
        const QString &line = lines.at(i);
        int width = 0;
        int idx = 0;
        while (idx < line.size()) {
            const QChar ch = line.at(idx);
            if (ch == QLatin1Char(' ')) {
                ++width;
            } else if (ch == QLatin1Char('\t')) {
                width += step - (width % step);
            } else if (ch == QLatin1Char('\r')) {
                // ignore CR
            } else {
                isBlank[i] = false;
                break;
            }
            ++idx;
        }
        rawIndent[i] = isBlank[i] ? 0 : width;
    }

    QVector<int> prevIndent(n, 0);
    int lastNonBlank = 0;
    for (int i = 0; i < n; ++i) {
        if (!isBlank[i])
            lastNonBlank = rawIndent[i];
        prevIndent[i] = lastNonBlank;
    }

    QVector<int> nextIndent(n, 0);
    lastNonBlank = 0;
    for (int i = n - 1; i >= 0; --i) {
        if (!isBlank[i])
            lastNonBlank = rawIndent[i];
        nextIndent[i] = lastNonBlank;
    }

    QVector<QVector<int>> out;
    out.resize(n);
    for (int i = 0; i < n; ++i) {
        const int eff = isBlank[i] ? qMin(prevIndent[i], nextIndent[i]) : rawIndent[i];
        int emitted = 0;
        for (int c = step; c <= eff && emitted < 16; c += step) {
            out[i].append(c);
            ++emitted;
        }
    }
    return out;
}

QVector<MultiCursorPasteEdit> planMultiCursorPaste(const QVector<EditorCursorRange> &selections,
                                                   const QString &clipboardText) {
    if (selections.isEmpty())
        return {};

    QVector<EditorCursorRange> normalized;
    normalized.reserve(selections.size());
    for (const auto &r : selections) {
        const int s = qMax(0, qMin(r.start, r.end));
        const int e = qMax(0, qMax(r.start, r.end));
        normalized.push_back({s, e});
    }
    std::sort(normalized.begin(), normalized.end(),
              [](const EditorCursorRange &a, const EditorCursorRange &b) {
                  return (a.start != b.start) ? (a.start < b.start) : (a.end < b.end);
              });

    QVector<EditorCursorRange> merged;
    merged.reserve(normalized.size());
    for (const auto &r : normalized) {
        if (!merged.isEmpty()) {
            auto &prev = merged.last();
            // Deduplicate identical zero-width carets or merge overlapping selections
            if (r.start < prev.end || (r.start == prev.start && r.end == prev.end)) {
                prev.end = qMax(prev.end, r.end);
                continue;
            }
        }
        merged.push_back(r);
    }

    QString clipNorm = clipboardText;
    clipNorm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    clipNorm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList clipLines = clipNorm.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    const bool linePerCursor = (merged.size() > 1 && clipLines.size() == merged.size());

    QVector<MultiCursorPasteEdit> edits;
    edits.reserve(merged.size());
    for (int i = 0; i < merged.size(); ++i) {
        const QString &payload = linePerCursor ? clipLines.at(i) : clipboardText;
        edits.push_back({merged.at(i).start, merged.at(i).end, payload});
    }
    return edits;
}

bool SqlEditor::formatCurrentStatement() {
    if (isReadOnly() || largeDocument_ || isJsonContext())
        return false;
    auto cursor = textCursor();
    const QString fullText = toPlainText();
    const QByteArray fullBytes = fullText.toUtf8();
    if (fullBytes.isEmpty() || fullBytes.size() > 1024 * 1024)
        return false;
    namespace sc = quesail::sql::compiler;
    const std::size_t selBegin = static_cast<std::size_t>(
        fullText.left(qBound(0, cursor.hasSelection() ? cursor.selectionStart() : cursor.position(), fullText.size())).toUtf8().size());
    const std::size_t selEnd = static_cast<std::size_t>(
        fullText.left(qBound(0, cursor.hasSelection() ? cursor.selectionEnd() : cursor.position(), fullText.size())).toUtf8().size());
    sc::FormatStyle style;
    sc::FormatOptions opts;
    opts.language.extension = extension_;
    opts.language.setServerVersions(serverVersions());
    opts.allowIncompleteParentheses = true;
    opts.bestEffortOnSyntaxError = true;
    const auto res = quesail::sql::cst::formatStatementRangePreservingTrivia(
        highlightDialect_, fullBytes.toStdString(), sc::SourceRange{selBegin, selEnd}, style, opts);
    if (!res.ok)
        return false;
    const QString outText = QString::fromStdString(res.newText);
    if (outText == fullText)
        return true;
    const int origPos = cursor.position();
    const int delta = outText.size() - fullText.size();
    const int end = qMax(0, document()->characterCount() - 1);
    cursor.beginEditBlock();
    cursor.setPosition(0);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.insertText(outText);
    cursor.setPosition(qBound(0, origPos + (origPos > outText.size() / 2 ? delta : 0), outText.size()));
    cursor.endEditBlock();
    setTextCursor(cursor);
    return true;
}

bool SqlEditor::formatSelectionOrDocumentWithPreset(const QString &presetId) {
    if (isReadOnly() || largeDocument_ || isJsonContext())
        return false;
    auto cursor = textCursor();
    const bool hasSel = cursor.hasSelection();
    const int begin = hasSel ? cursor.selectionStart() : 0;
    const int end = hasSel ? cursor.selectionEnd() : qMax(0, document()->characterCount() - 1);
    QString raw = hasSel ? cursor.selectedText() : toPlainText();
    raw.replace(QChar::ParagraphSeparator, QLatin1Char('\n'))
        .replace(QChar::LineSeparator, QLatin1Char('\n'));
    if (raw.trimmed().isEmpty())
        return false;
    namespace sc = quesail::sql::compiler;
    sc::FormatStyle style;
    try {
        style = sc::formatPreset(presetId.toStdString());
    } catch (const std::exception &) {
        return false;
    }
    sc::FormatOptions opts;
    opts.language.extension = extension_;
    opts.language.setServerVersions(serverVersions());
    opts.allowIncompleteParentheses = true;
    opts.bestEffortOnSyntaxError = true;
    if (hasSel) {
        const QString fullText = toPlainText();
        const std::string fullUtf8 = fullText.toUtf8().toStdString();
        const std::size_t byteBegin = static_cast<std::size_t>(fullText.left(begin).toUtf8().size());
        const std::size_t byteEnd = static_cast<std::size_t>(fullText.left(end).toUtf8().size());
        const auto formatted = quesail::sql::cst::formatSqlRangePreferred(
            highlightDialect_, fullUtf8, {byteBegin, byteEnd}, style, opts);
        if (!formatted.ok())
            return false;
        const QString outDoc = QString::fromStdString(formatted.sql);
        if (outDoc == fullText)
            return true;
        cursor.beginEditBlock();
        cursor.select(QTextCursor::Document);
        cursor.insertText(outDoc);
        cursor.endEditBlock();
        return true;
    }
    const auto formatted = quesail::sql::cst::formatSqlPreferred(
        highlightDialect_, raw.toStdString(), style, opts);
    if (!formatted.ok())
        return false;
    const QString outText = QString::fromStdString(formatted.sql);
    if (outText == raw)
        return true;
    cursor.beginEditBlock();
    cursor.setPosition(begin);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.insertText(outText);
    cursor.endEditBlock();
    return true;
}

bool SqlEditor::copySelectionOrDocumentAsCodeString(
    quesail::sql::compiler::CodeStringStyle codeStyle) {
    const QString sql = selectedSqlOrAll();
    if (sql.trimmed().isEmpty())
        return false;
    const std::string encoded =
        quesail::sql::compiler::formatSqlAsCodeString(sql.toStdString(), codeStyle);
    if (auto *cb = QApplication::clipboard())
        cb->setText(QString::fromStdString(encoded));
    return true;
}

void SqlEditor::addSqlFormatContextMenu(QMenu &menu) {
    if (isJsonContext() || largeDocument_)
        return;
    using Icon = quesail::ui::QuickActionIcon;
    using CS = quesail::sql::compiler::CodeStringStyle;
    menu.addSeparator();
    auto *fmtMenu = quesail::ui::addIconMenu(menu, Icon::Format, "SQL 格式化");
    fmtMenu->setObjectName(QStringLiteral("editorSqlFormatMenu"));
    if (!isReadOnly()) {
        auto *stmtAct = quesail::ui::addIconAction(*fmtMenu, Icon::Format, "格式化当前语句", this,
                                                   [this] { formatCurrentStatement(); });
        stmtAct->setObjectName(QStringLiteral("editorFormatCurrentStatement"));
        stmtAct->setShortcut(QKeySequence(Qt::ALT | Qt::SHIFT | Qt::Key_F));
        fmtMenu->addSeparator();
        auto *expAct = quesail::ui::addIconAction(*fmtMenu, Icon::Format, "按展开风格格式化", this,
                                                  [this] { formatSelectionOrDocumentWithPreset(QStringLiteral("Expanded")); });
        expAct->setObjectName(QStringLiteral("editorFormatExpanded"));
        auto *rivAct = quesail::ui::addIconAction(*fmtMenu, Icon::Format, "按河流风格格式化", this,
                                                  [this] { formatSelectionOrDocumentWithPreset(QStringLiteral("River")); });
        rivAct->setObjectName(QStringLiteral("editorFormatRiver"));
        auto *cmpAct = quesail::ui::addIconAction(*fmtMenu, Icon::Format, "按紧凑风格格式化", this,
                                                  [this] { formatSelectionOrDocumentWithPreset(QStringLiteral("Compact")); });
        cmpAct->setObjectName(QStringLiteral("editorFormatCompact"));
        auto *oneAct = quesail::ui::addIconAction(*fmtMenu, Icon::Edit, "压缩为单行 SQL", this,
                                                  [this] { formatSelectionOrDocumentWithPreset(QStringLiteral("OneLine")); });
        oneAct->setObjectName(QStringLiteral("editorFormatOneLine"));
        fmtMenu->addSeparator();
    }
    auto *codeMenu = quesail::ui::addIconMenu(*fmtMenu, Icon::Copy, "复制为代码字符串");
    codeMenu->setObjectName(QStringLiteral("editorCopyAsCodeStringMenu"));
    auto *quotedAct = quesail::ui::addIconAction(*codeMenu, Icon::Copy, "双引号拼接（Java / C# / Go / C++）", this,
                                                 [this] { copySelectionOrDocumentAsCodeString(CS::QuotedConcat); });
    quotedAct->setObjectName(QStringLiteral("editorCopyCodeQuoted"));
    auto *tripleAct = quesail::ui::addIconAction(*codeMenu, Icon::Copy, "多行文本块（Java / Python / Rust）", this,
                                                 [this] { copySelectionOrDocumentAsCodeString(CS::TripleQuoteBlock); });
    tripleAct->setObjectName(QStringLiteral("editorCopyCodeTriple"));
    auto *tickAct = quesail::ui::addIconAction(*codeMenu, Icon::Copy, "模板字符串（JS / TS / Go 反引号）", this,
                                               [this] { copySelectionOrDocumentAsCodeString(CS::BacktickTemplate); });
    tickAct->setObjectName(QStringLiteral("editorCopyCodeBacktick"));

    auto getMultiEdit = [this]() {
        auto *ctrl = findChild<quesail::ui::EditorMultiEditController *>(QStringLiteral("editorMultiEditCtrl"));
        if (!ctrl) {
            ctrl = new quesail::ui::EditorMultiEditController(this, this);
            ctrl->setObjectName(QStringLiteral("editorMultiEditCtrl"));
        }
        return ctrl;
    };
    menu.addSeparator();
    auto *nextOccAct = quesail::ui::addIconAction(menu, Icon::Search, "选择下一处相同词", this,
                                                  [getMultiEdit] { getMultiEdit()->selectNextOccurrence(); });
    nextOccAct->setObjectName(QStringLiteral("editorSelectNextOccurrence"));
    if (!isReadOnly()) {
        auto *renameAllAct = quesail::ui::addIconAction(menu, Icon::Edit, "批量重命名相同词", this,
                                                        [this, getMultiEdit] { getMultiEdit()->openRenameAllDialog(this); });
        renameAllAct->setObjectName(QStringLiteral("editorRenameAllOccurrences"));
    }
    auto *favAct = quesail::ui::addIconAction(menu, Icon::Query, "常用收藏查询", this, [this] {
        quesail::ui::FavoriteQueriesContext ctx;
        ctx.kind = diagnosticKind_;
        auto *dlg = quesail::ui::FavoriteQueriesDialog::openModeless(ctx, this);
        connect(dlg, &quesail::ui::FavoriteQueriesDialog::insertSqlRequested, this, [this](const QString &sql) {
            if (!isReadOnly()) insertPlainText(sql);
        });
    });
    favAct->setObjectName(QStringLiteral("editorFavoriteQueries"));
}
