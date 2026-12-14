#include "quesail/bigquery.hpp"
#include "quesail/sql_file_task.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/query_context.hpp"
#include "../sql/script_lines.hpp"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>

#include <algorithm>

namespace quesail {
namespace {
constexpr QueryLimits resultLimits{1, 64 * 1024, 4096};

void check(const QueryResult& result) {
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    if (result.cancelled) throw std::runtime_error("数据库操作已取消");
}

} // namespace

void validateSqlFileStatement(std::string_view statement, sql::Dialect dialect, bool transaction) {
    const auto tokens = sql::lex(statement, dialect).tokens;
    const auto first = std::find_if(tokens.cbegin(), tokens.cend(), [](const auto& token) {
        return token.kind != sql::TokenKind::Comment;
    });
    if (first == tokens.cend()) return;
    const auto word = [&](auto token) {
        return QByteArray(statement.data() + token->begin, int(token->end - token->begin)).toUpper();
    };
    const auto command = word(first);
    if (command == "\\" || command == "SOURCE" || command == "@" || command == ":")
        throw std::runtime_error("文件含有客户端指令，请使用对应数据库的命令行客户端");
    if (dialect == sql::Dialect::PostgreSQL && command == "COPY" &&
        std::any_of(first + 1, tokens.cend(), [&](const auto& token) {
            const auto name = word(&token);
            return token.kind == sql::TokenKind::Word && (name == "STDIN" || name == "STDOUT");
        }))
        throw std::runtime_error("COPY STDIN / STDOUT 需要 PostgreSQL 客户端。纯 SQL 转储可使用 INSERT 导出");
    if (!transaction) return;
    if (dialect == sql::Dialect::SQLServer) {
        // DECLARE and control blocks can now share an execution span with
        // later statements. BEGIN TRY and END CATCH are not transactions.
        if (sql::isCompoundDefinition(statement, dialect)) return;
        QByteArray previous;
        for (auto it = first; it != tokens.cend(); ++it) {
            if (it->kind == sql::TokenKind::Comment) continue;
            const auto current = it->kind == sql::TokenKind::Word ? word(it) : QByteArray{};
            if (current == "COMMIT" || current == "ROLLBACK" ||
                ((previous == "BEGIN" || previous == "SAVE") && (current == "TRAN" || current == "TRANSACTION")) ||
                (previous == "BEGIN" && current == "DISTRIBUTED"))
                throw std::runtime_error("文件自带事务语句，请关闭「使用事务」后执行");
            previous = current;
        }
        return;
    }
    if (command == "BEGIN" || command == "START" || command == "COMMIT" ||
        command == "END" || command == "ROLLBACK" || command == "ABORT" ||
        command == "SAVEPOINT" || command == "RELEASE")
        throw std::runtime_error("文件自带事务语句，请关闭「使用事务」后执行");
}

bool supportsSqlFileTransaction(const ConnectionProfile& profile) {
    const auto driver = profile.driver;
    return !profile.http.enabled && (driver == DatabaseKind::SQLite || driver == DatabaseKind::DuckDb ||
        isMySqlFamily(driver) || usesNativePostgres(driver) || driver == DatabaseKind::SQLServer);
}

bool supportsSqlFileForeignKeys(const ConnectionProfile& profile) {
    return !profile.readOnly && !profile.http.enabled &&
        (profile.driver == DatabaseKind::SQLite || isMySqlFamily(profile.driver));
}

QString formatFailedSqlExport(const QVector<FailedSqlStatement>& failures,
                              const QString& startedAt,
                              const QString& finishedAt) {
    if (failures.isEmpty())
        return {};
    QString out;
    out += QStringLiteral("-- Quesail 失败 SQL 导出\n");
    if (!startedAt.isEmpty() || !finishedAt.isEmpty()) {
        out += QStringLiteral("-- 执行时间: ") + startedAt + QStringLiteral(" -> ") + finishedAt + QLatin1Char('\n');
    }
    out += QStringLiteral("-- 失败语句数: %1\n").arg(failures.size());
    for (const auto& item : failures) {
        out += QStringLiteral("\n-- ----------------------------------------\n");
        QString fileName = item.file;
        fileName.replace(QLatin1Char('\r'), QLatin1Char(' ')).replace(QLatin1Char('\n'), QLatin1Char(' '));
        out += QStringLiteral("-- 文件: ") + fileName;
        if (item.line > 0)
            out += QStringLiteral(" (第 %1 行)").arg(item.line);
        out += QLatin1Char('\n');
        QString errText = item.error;
        errText.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
        const QStringList errLines = errText.split(QLatin1Char('\n'));
        for (int i = 0; i < errLines.size(); ++i) {
            out += (i == 0 ? QStringLiteral("-- 错误: ") : QStringLiteral("--        ")) +
                   errLines.at(i).trimmed() + QLatin1Char('\n');
        }
        QString sqlText = item.sql.trimmed();
        if (!sqlText.isEmpty() && !sqlText.endsWith(QLatin1Char(';')))
            sqlText += QLatin1Char(';');
        out += sqlText + QLatin1Char('\n');
    }
    return out;
}

namespace {
template<class Transform>
QString rewriteClientLines(const QString &script, sql::Dialect dialect, const Transform &transform) {
    const auto utf8 = script.toUtf8();
    const std::string_view source(utf8.constData(), std::size_t(utf8.size()));
    QByteArray output;
    std::size_t previous = 0;
    sql::detail::visitScriptLines(source, dialect, [&](std::size_t begin, std::size_t end) {
        const auto replacement = transform(QString::fromUtf8(source.data() + begin, int(end - begin)));
        if (!replacement) return false;
        output.append(source.data() + previous, int(begin - previous));
        output.append(replacement->toUtf8());
        previous = end;
        return true;
    });
    if (!previous) return script;
    output.append(source.data() + previous, int(source.size() - previous));
    return QString::fromUtf8(output);
}

bool sqlPlusDirective(const QString &line, QString *promptOut) {
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QString upper = trimmed.toUpper();
    const auto startsWord = [&](const QString& kw) {
        if (!upper.startsWith(kw))
            return false;
        return upper.size() == kw.size() || upper.at(kw.size()).isSpace();
    };
    if (startsWord(QStringLiteral("PROMPT"))) {
        if (promptOut)
            *promptOut = trimmed.mid(6).trimmed();
        return true;
    }
    if (startsWord(QStringLiteral("REM")) || startsWord(QStringLiteral("REMARK")) ||
        startsWord(QStringLiteral("SPOOL")) || startsWord(QStringLiteral("WHENEVER"))) {
        return true;
    }
    if (upper.startsWith(QStringLiteral("SET")) && upper.size() > 3 && upper.at(3).isSpace()) {
        const QString rest = upper.mid(3).trimmed();
        static const QStringList sqlPlusSetVars{
            QStringLiteral("DEFINE"), QStringLiteral("FEEDBACK"), QStringLiteral("SERVEROUTPUT"),
            QStringLiteral("SCAN"), QStringLiteral("ECHO"), QStringLiteral("VERIFY"),
            QStringLiteral("TIMING"), QStringLiteral("PAGESIZE"), QStringLiteral("LINESIZE"),
            QStringLiteral("HEADING"), QStringLiteral("TRIMOUT"), QStringLiteral("TRIMSPOOL"),
            QStringLiteral("TERMOUT"), QStringLiteral("WRAP"), QStringLiteral("LONG"),
            QStringLiteral("SQLBLANKLINES")
        };
        for (const auto& var : sqlPlusSetVars) {
            if (rest.startsWith(var) && (rest.size() == var.size() || rest.at(var.size()).isSpace())) {
                // UPDATE ... SET feedback = ... is SQL, even at the start of a line.
                const auto value = rest.mid(var.size()).trimmed();
                return !value.startsWith('=') && !value.startsWith("/*") && !value.startsWith("--");
            }
        }
    }
    return false;
}
} // namespace

QString stripOracleSqlPlusDirectives(const QString& script, QStringList* promptMessages, sql::Dialect dialect) {
    return rewriteClientLines(script, dialect, [&](const QString &line) -> std::optional<QString> {
        QString message;
        if (!sqlPlusDirective(line, &message)) return std::nullopt;
        if (promptMessages && !message.isEmpty()) promptMessages->append(message);
        return QString{};
    });
}

namespace {
QString cleanIncludeTarget(QString raw) {
    raw = raw.trimmed();
    if (raw.endsWith(QLatin1Char(';')))
        raw.chop(1);
    raw = raw.trimmed();
    if (raw.size() >= 2 &&
        ((raw.startsWith(QLatin1Char('\'')) && raw.endsWith(QLatin1Char('\''))) ||
         (raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"'))))) {
        raw = raw.mid(1, raw.size() - 2).trimmed();
    }
    return raw;
}

bool parseSqlIncludeDirective(const QString& rawLine, QString* targetOut, bool* relativeToCurrentOut) {
    const QString trimmed = rawLine.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QString upper = trimmed.toUpper();
    if (upper.startsWith(QStringLiteral("SOURCE")) && (trimmed.size() == 6 || trimmed.at(6).isSpace())) {
        *targetOut = cleanIncludeTarget(trimmed.mid(6));
        *relativeToCurrentOut = false;
        return !targetOut->isEmpty();
    }
    if (trimmed.startsWith(QStringLiteral("\\.")) && (trimmed.size() == 2 || trimmed.at(2).isSpace())) {
        *targetOut = cleanIncludeTarget(trimmed.mid(2));
        *relativeToCurrentOut = false;
        return !targetOut->isEmpty();
    }
    if (trimmed.startsWith(QStringLiteral("\\ir")) && (trimmed.size() == 3 || trimmed.at(3).isSpace())) {
        *targetOut = cleanIncludeTarget(trimmed.mid(3));
        *relativeToCurrentOut = true;
        return !targetOut->isEmpty();
    }
    if (trimmed.startsWith(QStringLiteral("\\i")) && (trimmed.size() == 2 || trimmed.at(2).isSpace())) {
        *targetOut = cleanIncludeTarget(trimmed.mid(2));
        *relativeToCurrentOut = false;
        return !targetOut->isEmpty();
    }
    if (trimmed.startsWith(QLatin1Char('@'))) {
        const bool currentRelative = trimmed.startsWith(QStringLiteral("@@"));
        const QString body = trimmed.mid(currentRelative ? 2 : 1).trimmed();
        if (body.isEmpty() || body.contains(QStringLiteral(":=")) || body.startsWith(QLatin1Char('@')))
            return false;
        const int eqIdx = body.indexOf(QLatin1Char('='));
        if (eqIdx >= 0 && !body.startsWith(QLatin1Char('"')) && !body.startsWith(QLatin1Char('\'')))
            return false;
        const QString candidate = cleanIncludeTarget(body);
        if (candidate.isEmpty())
            return false;
        const bool looksLikeFile = candidate.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive) ||
            candidate.contains(QLatin1Char('/')) || candidate.contains(QLatin1Char('\\')) ||
            currentRelative || body.startsWith(QLatin1Char('"')) || body.startsWith(QLatin1Char('\''));
        if (!looksLikeFile)
            return false;
        *targetOut = candidate;
        *relativeToCurrentOut = currentRelative;
        return true;
    }
    return false;
}

QString resolveIncludeFilePath(const QString& target, const QString& currentFilePath, const QString& rootDir,
                               bool preferCurrentDir) {
    const QFileInfo directInfo(target);
    if (directInfo.isAbsolute()) {
        if (directInfo.exists() && directInfo.isFile())
            return directInfo.canonicalFilePath().isEmpty() ? directInfo.absoluteFilePath() : directInfo.canonicalFilePath();
        return {};
    }
    const QString currentDir = QFileInfo(currentFilePath).dir().absolutePath();
    QStringList searchDirs;
    if (preferCurrentDir) {
        searchDirs << currentDir;
        if (rootDir != currentDir)
            searchDirs << rootDir;
    } else {
        if (!rootDir.isEmpty())
            searchDirs << rootDir;
        if (currentDir != rootDir)
            searchDirs << currentDir;
    }
    for (const QString& dir : searchDirs) {
        const QString candidate = QDir(dir).filePath(target);
        QFileInfo info(candidate);
        if (info.exists() && info.isFile())
            return info.canonicalFilePath().isEmpty() ? info.absoluteFilePath() : info.canonicalFilePath();
        if (!target.contains(QLatin1Char('.'))) {
            QFileInfo withExt(candidate + QStringLiteral(".sql"));
            if (withExt.exists() && withExt.isFile())
                return withExt.canonicalFilePath().isEmpty() ? withExt.absoluteFilePath() : withExt.canonicalFilePath();
        }
    }
    return {};
}

QString expandSqlFileIncludesImpl(const QString& filePath, const QString& rootDir,
                                    std::optional<ScriptEncoding> encoding, const SqlFileIncludeOptions& options,
                                    int depth, QStringList& activeStack, QSet<QString>& seenFiles,
                                    qint64& accumulatedBytes, SqlFileExpansionResult& out) {
    if (depth > options.maxDepth)
        throw std::runtime_error("SQL 文件嵌套包含层级超出限制");
    const QFileInfo info(filePath);
    const QString canonical = info.canonicalFilePath().isEmpty() ? info.absoluteFilePath() : info.canonicalFilePath();
    if (activeStack.contains(canonical))
        throw std::runtime_error(QStringLiteral("检测到 SQL 文件循环包含: %1").arg(info.fileName()).toStdString());
    if (depth > 0) {
        if (out.includedFiles.size() >= options.maxIncludedFiles)
            throw std::runtime_error("SQL 文件包含总数超出限制");
        if (!seenFiles.contains(canonical)) {
            seenFiles.insert(canonical);
            out.includedFiles.append(canonical);
        }
    }

    activeStack.append(canonical);
    const auto popGuard = qScopeGuard([&] { activeStack.removeLast(); });

    const auto doc = readScriptDocument(canonical, maxSqlTaskFileBytes, encoding);
    accumulatedBytes += doc.text.toUtf8().size();
    if (accumulatedBytes > options.maxTotalBytes)
        throw std::runtime_error("展开后的 SQL 脚本体积超出安全上限");

    QString normalized = doc.text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return rewriteClientLines(normalized, options.dialect, [&](const QString &line) -> std::optional<QString> {
        // A PROMPT or REM can itself contain unmatched quotes. Leave it for
        // the directive pass without letting it consume the next SQL line.
        if ((options.sqlPlusDirectives || options.dialect == sql::Dialect::Oracle) &&
            sqlPlusDirective(line, nullptr)) return line;
        QString target;
        bool preferCurrentDir = false;
        if (!parseSqlIncludeDirective(line, &target, &preferCurrentDir)) return std::nullopt;
        const auto resolved = resolveIncludeFilePath(target, canonical, rootDir, preferCurrentDir);
        if (resolved.isEmpty())
            throw std::runtime_error(QStringLiteral("无法定位被包含的 SQL 文件: %1").arg(target).toStdString());
        return expandSqlFileIncludesImpl(resolved, rootDir, encoding, options, depth + 1,
                                         activeStack, seenFiles, accumulatedBytes, out);
    });
}
} // namespace

SqlFileExpansionResult expandSqlFileIncludes(const QString& rootFilePath,
                                             std::optional<ScriptEncoding> encoding,
                                             const SqlFileIncludeOptions& options) {
    SqlFileExpansionResult result;
    const QFileInfo rootInfo(rootFilePath);
    if (!rootInfo.exists() || !rootInfo.isFile())
        throw std::runtime_error(QStringLiteral("找不到 SQL 脚本文件: %1").arg(rootFilePath).toStdString());
    QStringList activeStack;
    QSet<QString> seenFiles;
    qint64 accumulatedBytes = 0;
    result.sql = expandSqlFileIncludesImpl(rootInfo.absoluteFilePath(), rootInfo.dir().absolutePath(),
                                           encoding, options, 0, activeStack, seenFiles, accumulatedBytes, result);
    return result;
}

TaskResult executeSqlFileTask(const ConnectionProfile& profile, const SqlFileTask& request, const TaskContext& task) {
    const QDateTime startedAt = QDateTime::currentDateTime();
    QElapsedTimer totalTimer;
    totalTimer.start();
    TaskResult result;
    if (!supportsSqlFileTasks(profile.driver) || request.files.isEmpty() || request.files.size() > maxSqlTaskFiles)
        throw std::runtime_error("执行目标无效，或选择的 SQL 文件数量超出上限");
    if (request.transaction && (!supportsSqlFileTransaction(profile) || request.continueOnError))
        throw std::runtime_error("当前目标或执行选项不支持使用事务");
    if (request.disableForeignKeys && !supportsSqlFileForeignKeys(profile))
        throw std::runtime_error("当前目标不支持临时关闭外键检查");

    QVector<qint64> sizes;
    qint64 total = 0, completed = 0;
    for (const auto& path : request.files) {
        const auto size = std::clamp<qint64>(QFileInfo(path).size(), 0, maxSqlTaskFileBytes);
        sizes << size;
        total += size;
    }
    const auto report = [&](qint64 bytes, const QString& phase) {
        if (task.report) task.report({bytes, total, TaskUnit::Bytes, phase});
    };

    QStringList errors;
    QVector<FailedSqlStatement> failedStatements;
    // Count UTF-16 units. Every single accepted UTF-8 file fits, and multiple
    // files share a budget. Never export a clipped prefix as runnable SQL.
    qsizetype remainingSql = maxSqlTaskFileBytes;
    int omitted = 0;
    int succeeded = 0, attempted = 0, failures = 0;
    const auto fail = [&](const QString& file, const QString& error, int line = 0, const QString& failedSql = {}) {
        ++failures;
        if (errors.size() < 10)
            errors << (file + (line ? QString(" 第 %1 行").arg(line) : QString{}) + "\n" + error.left(500));
        if (failedSql.trimmed().isEmpty()) return;
        if (omitted || failedStatements.size() >= 2000 || failedSql.size() > remainingSql) {
            ++omitted;
            return;
        }
        remainingSql -= failedSql.size();
        failedStatements.push_back(FailedSqlStatement{file, line, failedSql, error.left(1024)});
    };
    std::unique_ptr<Database> db;
    bool inTransaction = false;
    const auto dialect = connectionScriptDialect(profile);
    SqlFileIncludeOptions includes;
    includes.dialect = dialect;
    includes.sqlPlusDirectives = usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng ||
        profile.driver == DatabaseKind::YashanDb || usesGaussCatalog(profile.driver);
    const sql::ScriptLimits fileLimits{maxSqlTaskFileBytes,
        std::size_t(std::clamp(request.statementLimit, 1, maxSqlFileStatements))};
    for (int current = 0; current < request.files.size() && !task.cancel->load(); ++current) {
        const auto path = request.files.at(current);
        const auto name = QFileInfo(path).fileName();
        try {
            report(completed, "读取 " + name);
            QString scriptText = request.expandIncludes
                ? expandSqlFileIncludes(path, request.encoding, includes).sql
                : readScriptDocument(path, maxSqlTaskFileBytes, request.encoding).text;
            if (request.expandReferences)
                scriptText = request.expandReferences(scriptText);
            if (includes.sqlPlusDirectives)
                scriptText = stripOracleSqlPlusDirectives(scriptText, nullptr, dialect);
            const auto bytes = scriptText.toUtf8();
            const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
            auto statements = sql::splitStatements(source, dialect, fileLimits);
            if (profile.driver==DatabaseKind::BigQuery && bigQueryTransactionScript(QString::fromUtf8(bytes)))
                statements={{0,std::size_t(bytes.size()),true}};
            for (const auto& statement : statements) {
                if (task.cancel->load()) break;
                validateSqlFileStatement(sql::statementSource(source, statement, dialect),
                                         sql::statementLexicalDialect(dialect, statement), request.transaction);
            }
            if (task.cancel->load()) break;
            if (!db) {
                report(completed, "连接数据库");
                auto session = connectDatabase(profile);
                if (task.cancel->load()) break;
                applyQuerySchema(*session, profile, request.schema, task.cancel);
                if (request.disableForeignKeys)
                    check(session->execute(profile.driver == DatabaseKind::SQLite ? "PRAGMA foreign_keys = OFF"
                        : "SET SESSION FOREIGN_KEY_CHECKS = 0", resultLimits, task.cancel));
                session->setAutoCommit(!request.transaction);
                if (request.transaction) {
                    check(session->transaction(TransactionAction::Begin, task.cancel));
                    inTransaction = true;
                }
                db = std::move(session);
            }
            int line = 1;
            std::size_t previous = 0;
            QElapsedTimer progressTimer;
            progressTimer.start();
            bool firstStatement = true;
            for (const auto& span : statements) {
                if (task.cancel->load()) break;
                const auto sourceSql = sql::statementSource(source, span, dialect);
                line += int(std::count(source.data() + previous, source.data() + span.begin, '\n'));
                previous = span.begin;
                const auto leading = sourceSql.find_first_not_of(" \t\r\n");
                const auto statementLine = line + int(std::count(sourceSql.begin(), sourceSql.begin() + qMin(leading, sourceSql.size()), '\n'));
                if (firstStatement || progressTimer.elapsed() >= 50) {
                    report(completed + sizes.at(current) * qint64(span.begin) / qMax<qint64>(1, qint64(source.size())), "执行 " + name);
                    progressTimer.restart();
                    firstStatement = false;
                }
                ++attempted;
                const auto statement = QString::fromUtf8(sourceSql.data(), int(sourceSql.size()));
                try {
                    const auto outcome = span.compound ? db->executeDefinition(statement, resultLimits, task.cancel)
                                                      : db->execute(statement, resultLimits, task.cancel);
                    if (outcome.cancelled || task.cancel->load()) { result.cancelled = true; break; }
                    check(outcome);
                    ++succeeded;
                } catch (const std::exception& error) {
                    if (task.cancel->load()) break;
                    fail(name, QString::fromUtf8(error.what()), statementLine, statement);
                    if (!request.continueOnError || !db->healthy()) break;
                }
            }
        } catch (const std::exception& error) {
            if (!task.cancel->load()) fail(name, QString::fromUtf8(error.what()));
        }
        if (result.cancelled || (failures && (!request.continueOnError || (db && !db->healthy())))) break;
        completed += sizes.at(current);
        report(completed, "已处理 " + name);
    }
    result.cancelled |= task.cancel->load();
    QString transactionStatus;
    if (inTransaction) {
        const bool rollback = result.cancelled || failures;
        try {
            check(db->transaction(rollback ? TransactionAction::Rollback : TransactionAction::Commit,
                                  rollback ? cancellation() : task.cancel));
            transactionStatus = rollback ? "\n已回滚当前事务" : "\n事务已提交";
        } catch (const std::exception& error) {
            fail("事务结束失败", QString::fromUtf8(error.what()));
        }
    }
    const QDateTime finishedAt = QDateTime::currentDateTime();
    const QString startedStr = startedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString finishedStr = finishedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (failures > errors.size()) errors << QString("另有 %1 项错误").arg(failures - errors.size());
    result.error = errors.join("\n\n");
    result.detail = QString("执行 %1 条，成功 %2 条，错误 %3 项").arg(attempted).arg(succeeded).arg(failures) +
                    transactionStatus +
                    QString("\n开始时间：%1 · 结束时间：%2 · 耗时：%3 ms")
                        .arg(startedStr, finishedStr).arg(totalTimer.elapsed());
    if (!failedStatements.isEmpty())
        result.failedSqlExport = formatFailedSqlExport(failedStatements, startedStr, finishedStr);
    if (omitted) {
        const auto notice = QStringLiteral("已达到失败 SQL 导出上限，另有 %1 条语句未导出，请查看原文件。").arg(omitted);
        result.detail += "\n" + notice;
        result.failedSqlExport.prepend("-- " + notice + "\n");
    }
    result.payload = attempted > 0;
    return result;
}
}
