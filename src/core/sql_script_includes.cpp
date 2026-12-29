// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_script_includes.hpp"

#include "quesail/i18n.hpp"
#include "quesail/script_document.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

QString cleanTarget(QString raw, int *leadTrim = nullptr, int *tailTrim = nullptr) {
    int left = 0;
    int right = int(raw.size());
    while (left < right && raw.at(left).isSpace())
        ++left;
    while (right > left && raw.at(right - 1).isSpace())
        --right;
    if (right > left && raw.at(right - 1) == QLatin1Char(';')) {
        --right;
        while (right > left && raw.at(right - 1).isSpace())
            --right;
    }
    if (right - left >= 2) {
        const QChar f = raw.at(left);
        const QChar l = raw.at(right - 1);
        if ((f == QLatin1Char('"') && l == QLatin1Char('"')) ||
            (f == QLatin1Char('\'') && l == QLatin1Char('\''))) {
            ++left;
            --right;
        }
    }
    if (leadTrim) *leadTrim = left;
    if (tailTrim) *tailTrim = int(raw.size()) - right;
    return raw.mid(left, right - left).trimmed();
}

std::optional<ScriptIncludeMatch> parseLineDirective(const QString &line, int lineOffset) {
    const int len = int(line.size());
    int i = 0;
    while (i < len && line.at(i).isSpace())
        ++i;
    if (i >= len)
        return std::nullopt;
    const QString trimmed = line.mid(i);
    const QString upper = trimmed.toUpper();

    int prefixLen = 0;
    QString directive;
    bool preferCurrent = false;
    bool allowBareAt = false;

    if (upper.startsWith(QStringLiteral("@INCLUDE")) &&
        (trimmed.size() == 8 || trimmed.at(8).isSpace())) {
        prefixLen = 8;
        directive = QStringLiteral("@include");
        preferCurrent = true;
    } else if (upper.startsWith(QStringLiteral("SOURCE")) &&
               (trimmed.size() == 6 || trimmed.at(6).isSpace())) {
        prefixLen = 6;
        directive = QStringLiteral("SOURCE");
    } else if (trimmed.startsWith(QStringLiteral("\\.")) &&
               (trimmed.size() == 2 || trimmed.at(2).isSpace())) {
        prefixLen = 2;
        directive = QStringLiteral("\\.");
    } else if (trimmed.startsWith(QStringLiteral("\\ir")) &&
               (trimmed.size() == 3 || trimmed.at(3).isSpace())) {
        prefixLen = 3;
        directive = QStringLiteral("\\ir");
        preferCurrent = true;
    } else if (trimmed.startsWith(QStringLiteral("\\i")) &&
               (trimmed.size() == 2 || trimmed.at(2).isSpace())) {
        prefixLen = 2;
        directive = QStringLiteral("\\i");
    } else if (trimmed.startsWith(QLatin1Char('@'))) {
        const bool dbl = trimmed.startsWith(QStringLiteral("@@"));
        prefixLen = dbl ? 2 : 1;
        directive = dbl ? QStringLiteral("@@") : QStringLiteral("@");
        preferCurrent = dbl;
        allowBareAt = true;
    } else {
        return std::nullopt;
    }

    const QString rest = trimmed.mid(prefixLen);
    if (allowBareAt) {
        const QString check = rest.trimmed();
        if (check.isEmpty() || check.contains(QStringLiteral(":=")) || check.startsWith(QLatin1Char('@')))
            return std::nullopt;
        const int eqIdx = check.indexOf(QLatin1Char('='));
        if (eqIdx >= 0 && !check.startsWith(QLatin1Char('"')) && !check.startsWith(QLatin1Char('\'')))
            return std::nullopt;
    }

    int leadTrim = 0;
    int tailTrim = 0;
    const QString target = cleanTarget(rest, &leadTrim, &tailTrim);
    if (target.isEmpty())
        return std::nullopt;

    if (allowBareAt) {
        const bool quoted = rest.trimmed().startsWith(QLatin1Char('"')) ||
                            rest.trimmed().startsWith(QLatin1Char('\''));
        const bool looksLikeFile = target.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive) ||
                                   target.endsWith(QStringLiteral(".ddl"), Qt::CaseInsensitive) ||
                                   target.endsWith(QStringLiteral(".dml"), Qt::CaseInsensitive) ||
                                   target.contains(QLatin1Char('/')) ||
                                   target.contains(QLatin1Char('\\')) ||
                                   preferCurrent || quoted;
        if (!looksLikeFile)
            return std::nullopt;
    }

    // Reject obvious trailing garbage like "@@VERSION" (no extension, no slash, uppercase system var)
    if (allowBareAt && preferCurrent && !target.contains(QLatin1Char('/')) &&
        !target.contains(QLatin1Char('\\')) && !target.contains(QLatin1Char('.'))) {
        return std::nullopt;
    }

    ScriptIncludeMatch m;
    m.directive = directive;
    m.target = target;
    m.startOffset = lineOffset + i;
    m.endOffset = lineOffset + len;
    m.targetStart = lineOffset + i + prefixLen + leadTrim;
    m.targetEnd = lineOffset + len - tailTrim;
    m.preferCurrentDir = preferCurrent || target.startsWith(QStringLiteral("./")) ||
                         target.startsWith(QStringLiteral("../"));
    return m;
}

std::optional<ScriptIncludeMatch> parseInlineFileTemplate(const QString &sql, int openBracePos) {
    if (openBracePos < 0 || sql.mid(openBracePos, 2) != QLatin1String("{{"))
        return std::nullopt;
    const int closePos = sql.indexOf(QStringLiteral("}}"), openBracePos + 2);
    if (closePos < 0)
        return std::nullopt;
    const int newlinePos = sql.indexOf(QLatin1Char('\n'), openBracePos + 2);
    if (newlinePos >= 0 && newlinePos < closePos)
        return std::nullopt;
    const QString inner = sql.mid(openBracePos + 2, closePos - openBracePos - 2);
    const int colon = inner.indexOf(QLatin1Char(':'));
    if (colon < 0)
        return std::nullopt;
    const QString kind = inner.left(colon).trimmed().toLower();
    if (kind != QLatin1String("file"))
        return std::nullopt;
    int leadTrim = 0;
    int tailTrim = 0;
    const QString rawTarget = inner.mid(colon + 1);
    const QString target = cleanTarget(rawTarget, &leadTrim, &tailTrim);
    if (target.isEmpty())
        return std::nullopt;

    ScriptIncludeMatch m;
    m.directive = QStringLiteral("{{file:}}");
    m.target = target;
    m.startOffset = openBracePos;
    m.endOffset = closePos + 2;
    m.targetStart = openBracePos + 2 + colon + 1 + leadTrim;
    m.targetEnd = closePos - tailTrim;
    m.preferCurrentDir = target.startsWith(QStringLiteral("./")) || target.startsWith(QStringLiteral("../"));
    m.inlineTemplate = true;
    return m;
}

bool isScriptExtension(const QString &fileName) {
    const QString lower = fileName.toLower();
    return lower.endsWith(QStringLiteral(".sql")) || lower.endsWith(QStringLiteral(".ddl")) ||
           lower.endsWith(QStringLiteral(".dml")) || lower.endsWith(QStringLiteral(".pks")) ||
           lower.endsWith(QStringLiteral(".pkb")) || lower.endsWith(QStringLiteral(".prc")) ||
           lower.endsWith(QStringLiteral(".fnc"));
}

bool isIgnoredDirName(const QString &name) {
    return name.startsWith(QLatin1Char('.')) || name == QLatin1String("node_modules") ||
           name == QLatin1String("build") || name == QLatin1String("dist") ||
           name == QLatin1String("target");
}

QString normalizeCandidate(const QString &candidate) {
    QFileInfo info(candidate);
    if (!info.exists() || !info.isFile())
        return {};
    const QString canon = info.canonicalFilePath();
    return canon.isEmpty() ? info.absoluteFilePath() : canon;
}

QString displayIncludeLabel(const QString &target, const QString &resolvedPath,
                            const QString &currentScriptPath, const QStringList &searchRoots) {
    if (!currentScriptPath.isEmpty()) {
        const QDir base = QFileInfo(currentScriptPath).dir();
        const QString rel = QDir::fromNativeSeparators(base.relativeFilePath(resolvedPath));
        if (!rel.isEmpty() && !rel.startsWith(QStringLiteral("../..")))
            return rel;
    }
    for (const QString &root : searchRoots) {
        if (root.isEmpty()) continue;
        const QString rel = QDir::fromNativeSeparators(QDir(root).relativeFilePath(resolvedPath));
        if (!rel.isEmpty() && !rel.startsWith(QStringLiteral("../")))
            return rel;
    }
    return target;
}

QString expandSqlText(const QString &rawSql,
                      const QString &currentScriptPath,
                      const QStringList &searchRoots,
                      const EditorScriptIncludeOptions &options,
                      int depth,
                      QStringList &activeStack,
                      QSet<QString> &seenFiles,
                      qint64 &totalBytes,
                      EditorScriptExpansionResult &out) {
    if (depth > options.maxDepth)
        throw std::runtime_error(quesail::trText(QStringLiteral("SQL 脚本引用嵌套层级超出限制（最多 %1 层）"))
                                     .arg(options.maxDepth).toStdString());

    QString normalized = rawSql;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const auto expandOneFile = [&](const QString &target, bool preferCurrentDir) -> QString {
        const QString resolved = resolveEditorScriptIncludePath(
            target, currentScriptPath, searchRoots, preferCurrentDir);
        if (resolved.isEmpty())
            throw std::runtime_error(quesail::trText(QStringLiteral("无法定位引用的 SQL 脚本：%1"))
                                         .arg(target).toStdString());
        if (activeStack.contains(resolved))
            throw std::runtime_error(quesail::trText(QStringLiteral("检测到 SQL 脚本循环引用：%1"))
                                         .arg(QFileInfo(resolved).fileName()).toStdString());
        if (depth + 1 > options.maxDepth)
            throw std::runtime_error(quesail::trText(QStringLiteral("SQL 脚本引用嵌套层级超出限制（最多 %1 层）"))
                                         .arg(options.maxDepth).toStdString());
        if (!seenFiles.contains(resolved)) {
            if (int(out.includedFiles.size()) >= options.maxIncludedFiles)
                throw std::runtime_error(quesail::trText(QStringLiteral("SQL 脚本引用总数超出限制（最多 %1 个）"))
                                             .arg(options.maxIncludedFiles).toStdString());
            seenFiles.insert(resolved);
            out.includedFiles.append(resolved);
        }
        const ScriptDocument doc = readScriptDocument(resolved, int(qMin<qint64>(options.maxTotalBytes, 16 * 1024 * 1024)));
        totalBytes += doc.text.toUtf8().size();
        if (totalBytes > options.maxTotalBytes)
            throw std::runtime_error(quesail::trText(QStringLiteral("展开后的 SQL 脚本体积超出安全上限")).toStdString());

        activeStack.append(resolved);
        const auto pop = qScopeGuard([&] { activeStack.removeLast(); });
        const QString inner = expandSqlText(doc.text, resolved, searchRoots, options,
                                            depth + 1, activeStack, seenFiles, totalBytes, out);
        if (!options.emitSourceComments)
            return inner;
        const QString label = displayIncludeLabel(target, resolved, options.currentScriptPath, searchRoots);
        return QStringLiteral("-- >>> @include %1\n%2\n-- <<< end %1").arg(label, inner);
    };

    const int n = int(normalized.size());
    QString result;
    result.reserve(n);

    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inBlockComment = false;
    bool inDollar = false;
    QString dollarTag;

    int pos = 0;
    while (pos < n) {
        int lineEnd = normalized.indexOf(QLatin1Char('\n'), pos);
        if (lineEnd < 0) lineEnd = n;
        const QString line = normalized.mid(pos, lineEnd - pos);

        const bool atSafeTopLevel = !inSingle && !inDouble && !inBacktick && !inBlockComment && !inDollar;
        if (atSafeTopLevel) {
            if (const auto lineMatch = parseLineDirective(line, 0)) {
                result.append(expandOneFile(lineMatch->target, lineMatch->preferCurrentDir));
                if (lineEnd < n) result.append(QLatin1Char('\n'));
                pos = (lineEnd < n) ? (lineEnd + 1) : n;
                continue;
            }
        }

        // Scan line char-by-char to preserve strings/comments while expanding inline {{file: ...}}
        const int lineLen = int(line.size());
        int i = 0;
        while (i < lineLen) {
            const QChar ch = line.at(i);
            const QChar next = (i + 1 < lineLen) ? line.at(i + 1) : QChar();

            if (inBlockComment) {
                if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                    result.append(QStringLiteral("*/"));
                    inBlockComment = false;
                    i += 2;
                    continue;
                }
                result.append(ch);
                ++i;
                continue;
            }
            if (inDollar) {
                if (ch == QLatin1Char('$') && line.mid(i, int(dollarTag.size())) == dollarTag) {
                    result.append(dollarTag);
                    i += int(dollarTag.size());
                    inDollar = false;
                    dollarTag.clear();
                    continue;
                }
                result.append(ch);
                ++i;
                continue;
            }
            if (inSingle) {
                result.append(ch);
                if (ch == QLatin1Char('\\') && next != QChar()) {
                    result.append(next);
                    i += 2;
                    continue;
                }
                if (ch == QLatin1Char('\'')) {
                    if (next == QLatin1Char('\'')) {
                        result.append(next);
                        i += 2;
                        continue;
                    }
                    inSingle = false;
                }
                ++i;
                continue;
            }
            if (inDouble) {
                result.append(ch);
                if (ch == QLatin1Char('"')) {
                    if (next == QLatin1Char('"')) {
                        result.append(next);
                        i += 2;
                        continue;
                    }
                    inDouble = false;
                }
                ++i;
                continue;
            }
            if (inBacktick) {
                result.append(ch);
                if (ch == QLatin1Char('`')) {
                    if (next == QLatin1Char('`')) {
                        result.append(next);
                        i += 2;
                        continue;
                    }
                    inBacktick = false;
                }
                ++i;
                continue;
            }

            // Line comment --
            if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
                result.append(line.mid(i));
                break;
            }
            // Block comment /*
            if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
                result.append(QStringLiteral("/*"));
                inBlockComment = true;
                i += 2;
                continue;
            }
            // Dollar quote $$ or $tag$
            if (ch == QLatin1Char('$') && (sql::isPostgresLexicalDialect(options.dialect) ||
                                           options.dialect == sql::Dialect::Snowflake)) {
                int endTag = i + 1;
                while (endTag < lineLen && (line.at(endTag).isLetterOrNumber() || line.at(endTag) == QLatin1Char('_')))
                    ++endTag;
                if (endTag < lineLen && line.at(endTag) == QLatin1Char('$')) {
                    dollarTag = line.mid(i, endTag - i + 1);
                    result.append(dollarTag);
                    i = endTag + 1;
                    inDollar = true;
                    continue;
                }
            }
            if (ch == QLatin1Char('\'')) { inSingle = true; result.append(ch); ++i; continue; }
            if (ch == QLatin1Char('"')) { inDouble = true; result.append(ch); ++i; continue; }
            if (ch == QLatin1Char('`')) { inBacktick = true; result.append(ch); ++i; continue; }

            // Inline {{file: ...}}
            if (ch == QLatin1Char('{') && next == QLatin1Char('{')) {
                if (const auto tpl = parseInlineFileTemplate(line, i)) {
                    result.append(QLatin1Char('\n'));
                    result.append(expandOneFile(tpl->target, tpl->preferCurrentDir));
                    result.append(QLatin1Char('\n'));
                    i = tpl->endOffset;
                    continue;
                }
            }

            result.append(ch);
            ++i;
        }
        if (lineEnd < n) result.append(QLatin1Char('\n'));
        pos = (lineEnd < n) ? (lineEnd + 1) : n;
    }

    return result;
}

} // namespace

bool mayHaveEditorScriptIncludes(const QString &sql) {
    if (sql.isEmpty())
        return false;
    return sql.contains(QStringLiteral("@include"), Qt::CaseInsensitive) ||
           sql.contains(QStringLiteral("{{file"), Qt::CaseInsensitive) ||
           sql.contains(QStringLiteral("source "), Qt::CaseInsensitive) ||
           sql.contains(QStringLiteral("source\t"), Qt::CaseInsensitive) ||
           sql.contains(QStringLiteral("\\i ")) ||
           sql.contains(QStringLiteral("\\i\t")) ||
           sql.contains(QStringLiteral("\\ir ")) ||
           sql.contains(QStringLiteral("\\ir\t")) ||
           sql.contains(QStringLiteral("\\. ")) ||
           sql.contains(QStringLiteral("\\.\t")) ||
           sql.contains(QLatin1Char('@'));
}

std::optional<ScriptIncludeMatch> parseScriptIncludeAtPosition(const QString &sql, int cursorOffset) {
    if (sql.isEmpty() || cursorOffset < 0 || cursorOffset > int(sql.size()))
        return std::nullopt;
    int lineStart = sql.lastIndexOf(QLatin1Char('\n'), qMax(0, cursorOffset - 1));
    lineStart = (lineStart < 0) ? 0 : (lineStart + 1);
    int lineEnd = sql.indexOf(QLatin1Char('\n'), cursorOffset);
    if (lineEnd < 0) lineEnd = int(sql.size());
    const QString line = sql.mid(lineStart, lineEnd - lineStart);
    const int relCursor = cursorOffset - lineStart;

    if (const auto lineMatch = parseLineDirective(line, lineStart)) {
        if (cursorOffset >= lineMatch->startOffset && cursorOffset <= lineMatch->endOffset)
            return lineMatch;
    }

    int scan = 0;
    while (scan < int(line.size())) {
        const int openPos = line.indexOf(QStringLiteral("{{"), scan);
        if (openPos < 0) break;
        if (const auto tpl = parseInlineFileTemplate(line, openPos)) {
            if (relCursor >= tpl->startOffset && relCursor <= tpl->endOffset) {
                ScriptIncludeMatch abs = *tpl;
                abs.startOffset += lineStart;
                abs.endOffset += lineStart;
                abs.targetStart += lineStart;
                abs.targetEnd += lineStart;
                return abs;
            }
            scan = tpl->endOffset;
        } else {
            scan = openPos + 2;
        }
    }
    return std::nullopt;
}

QString resolveEditorScriptIncludePath(const QString &target,
                                       const QString &currentScriptPath,
                                       const QStringList &searchRoots,
                                       bool preferCurrentDir) {
    const QString trimmed = target.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QFileInfo direct(trimmed);
    if (direct.isAbsolute()) {
        const QString exact = normalizeCandidate(trimmed);
        if (!exact.isEmpty()) return exact;
        if (!trimmed.contains(QLatin1Char('.')))
            return normalizeCandidate(trimmed + QStringLiteral(".sql"));
        return {};
    }

    QStringList dirs;
    const QString currentDir = currentScriptPath.isEmpty() ? QString() : QFileInfo(currentScriptPath).dir().absolutePath();
    if (preferCurrentDir || trimmed.startsWith(QStringLiteral("./")) || trimmed.startsWith(QStringLiteral("../"))) {
        if (!currentDir.isEmpty()) dirs.append(currentDir);
        for (const QString &root : searchRoots)
            if (!root.isEmpty() && !dirs.contains(root)) dirs.append(root);
    } else {
        if (!currentDir.isEmpty()) dirs.append(currentDir);
        for (const QString &root : searchRoots)
            if (!root.isEmpty() && !dirs.contains(root)) dirs.append(root);
    }

    for (const QString &dir : dirs) {
        const QString candidate = QDir(dir).filePath(trimmed);
        const QString exact = normalizeCandidate(candidate);
        if (!exact.isEmpty()) return exact;
        if (!QFileInfo(trimmed).fileName().contains(QLatin1Char('.'))) {
            const QString withExt = normalizeCandidate(candidate + QStringLiteral(".sql"));
            if (!withExt.isEmpty()) return withExt;
        }
    }
    return {};
}

EditorScriptExpansionResult expandEditorScriptIncludes(const QString &inputSql,
                                                       const EditorScriptIncludeOptions &options) {
    EditorScriptExpansionResult out;
    QStringList activeStack;
    QSet<QString> seenFiles;
    if (!options.currentScriptPath.isEmpty()) {
        const QString canon = normalizeCandidate(options.currentScriptPath);
        if (!canon.isEmpty()) activeStack.append(canon);
    }
    qint64 totalBytes = inputSql.toUtf8().size();
    if (totalBytes > options.maxTotalBytes)
        throw std::runtime_error(quesail::trText(QStringLiteral("展开后的 SQL 脚本体积超出安全上限")).toStdString());

    out.sql = expandSqlText(inputSql, options.currentScriptPath, options.searchRoots,
                            options, 0, activeStack, seenFiles, totalBytes, out);
    return out;
}

QStringList listAvailableScriptIncludePaths(const QString &currentScriptPath,
                                            const QStringList &searchRoots,
                                            int maxResults) {
    QStringList roots;
    if (!currentScriptPath.isEmpty()) {
        const QString d = QFileInfo(currentScriptPath).dir().absolutePath();
        if (!d.isEmpty() && QDir(d).exists()) roots.append(d);
    }
    for (const QString &r : searchRoots) {
        if (!r.isEmpty() && QDir(r).exists() && !roots.contains(r))
            roots.append(r);
    }

    const QString selfCanon = currentScriptPath.isEmpty() ? QString() : normalizeCandidate(currentScriptPath);
    QSet<QString> uniqueRel;
    QStringList out;

    const auto walkDir = [&](const QString &baseRoot) {
        QDir baseDir(baseRoot);
        QStringList pending{baseRoot};
        int visitedDirs = 0;
        while (!pending.isEmpty() && int(out.size()) < maxResults && visitedDirs < 200) {
            const QString cur = pending.takeFirst();
            ++visitedDirs;
            QDir dir(cur);
            const auto entries = dir.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QFileInfo &info : entries) {
                if (info.isDir()) {
                    if (!isIgnoredDirName(info.fileName()))
                        pending.append(info.absoluteFilePath());
                    continue;
                }
                if (!isScriptExtension(info.fileName()))
                    continue;
                const QString canon = info.canonicalFilePath();
                if (!selfCanon.isEmpty() && !canon.isEmpty() && canon == selfCanon)
                    continue;
                const QString rel = QDir::fromNativeSeparators(baseDir.relativeFilePath(info.absoluteFilePath()));
                if (rel.isEmpty() || uniqueRel.contains(rel))
                    continue;
                uniqueRel.insert(rel);
                out.append(rel);
                if (int(out.size()) >= maxResults)
                    return;
            }
        }
    };

    for (const QString &root : roots) {
        walkDir(root);
        if (int(out.size()) >= maxResults)
            break;
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

} // namespace quesail
