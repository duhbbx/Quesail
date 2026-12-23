#include "quesail/bigquery.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql_file_task.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/query_context.hpp"
#include "../sql/script_lines.hpp"
#include "quesail/sql/client_line.hpp"

#include <QDateTime>
#include <QStringView>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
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

enum class ClientCommand { None, Directive, CopyStream };

ClientCommand fileClientCommand(std::string_view statement, sql::Dialect dialect,
                                const std::vector<sql::Token> &tokens) {
    const auto first = std::find_if(tokens.cbegin(), tokens.cend(), [](const auto& token) {
        return token.kind != sql::TokenKind::Comment;
    });
    if (first == tokens.cend()) return ClientCommand::None;
    const auto word = [&](const sql::Token &token) {
        return QByteArray::fromRawData(statement.data() + token.begin, int(token.end - token.begin)).toUpper();
    };
    const auto command = word(*first);
    if (command == "\\" || command == "SOURCE" || command == "@" || command == ":")
        return ClientCommand::Directive;
    if (sql::isPostgresLexicalDialect(dialect) && command == "COPY") {
        // Only the stream endpoint is a client directive. A column named stdin
        // and a SELECT inside COPY (...) must not change the classification.
        int depth = 0;
        bool endpoint = false;
        for (auto it = first + 1; it != tokens.cend(); ++it) {
            if (it->kind == sql::TokenKind::Comment) continue;
            if (it->kind == sql::TokenKind::Symbol) {
                if (statement[it->begin] == '(') ++depth;
                if (statement[it->begin] == ')') --depth;
            }
            if (depth) continue;
            if (it->kind != sql::TokenKind::Word) {
                endpoint = false;
                continue;
            }
            const auto name = word(*it);
            if (endpoint && (name == "STDIN" || name == "STDOUT"))
                return ClientCommand::CopyStream;
            endpoint = name == "FROM" || name == "TO";
        }
    }
    return ClientCommand::None;
}

} // namespace

void validateSqlFileStatement(std::string_view statement, sql::Dialect dialect, bool transaction) {
    const auto tokens = sql::lex(statement, dialect).tokens;
    const auto clientCommand = fileClientCommand(statement, dialect, tokens);
    if (clientCommand == ClientCommand::Directive)
        throw std::runtime_error("文件含有客户端指令，请使用对应数据库的命令行客户端");
    if (clientCommand == ClientCommand::CopyStream)
        throw std::runtime_error("COPY STDIN / STDOUT 需要 PostgreSQL 客户端。纯 SQL 转储可使用 INSERT 导出");
    if (!transaction) return;
    const auto first = std::find_if(tokens.cbegin(), tokens.cend(), [](const auto& token) {
        return token.kind != sql::TokenKind::Comment;
    });
    if (first == tokens.cend()) return;
    const auto word = [&](auto token) {
        return QByteArray(statement.data() + token->begin, int(token->end - token->begin)).toUpper();
    };
    const auto command = word(first);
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
        out += quesail::trText(QStringLiteral("-- 执行时间: %1 -> %2\n")).arg(startedAt, finishedAt);
    }
    out += quesail::trText(QStringLiteral("-- 失败语句数: %1\n")).arg(failures.size());
    for (const auto& item : failures) {
        out += QStringLiteral("\n-- ----------------------------------------\n");
        QString fileName = item.file;
        fileName.replace(QLatin1Char('\r'), QLatin1Char(' ')).replace(QLatin1Char('\n'), QLatin1Char(' '));
        out += quesail::trText(QStringLiteral("-- 文件: %1")).arg(fileName);
        if (item.line > 0)
            out += quesail::trText(QStringLiteral(" (第 %1 行)")).arg(item.line);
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
        throw std::runtime_error(quesail::trText(QStringLiteral("检测到 SQL 文件循环包含: %1")).arg(info.fileName()).toStdString());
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
            throw std::runtime_error(quesail::trText(QStringLiteral("无法定位被包含的 SQL 文件: %1")).arg(target).toStdString());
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
        throw std::runtime_error(quesail::trText(QStringLiteral("找不到 SQL 脚本文件: %1")).arg(rootFilePath).toStdString());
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

    const bool streamCapable = canStreamSqlFileExecution(profile, request);
    const qint64 maxAllowedSize = streamCapable ? maxSqlTaskStreamFileBytes : qint64(maxSqlTaskFileBytes);
    QVector<qint64> sizes;
    qint64 total = 0, completed = 0;
    for (const auto& path : request.files) {
        const auto size = std::clamp<qint64>(QFileInfo(path).size(), 0, maxAllowedSize);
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
    const auto fail = [&](const QString& file, const QString& error, int line = 0, const QString& failedSql = {}, int spanStartLine = 0) {
        ++failures;
        if (errors.size() < 10)
            errors << formatSqlFileErrorEntry(file, error, line, failedSql, spanStartLine);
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
    const auto ensureConnected = [&]() -> Database& {
        if (!db) {
            report(completed, "连接数据库");
            auto session = connectDatabase(profile);
            if (task.cancel->load()) throw std::runtime_error("数据库操作已取消");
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
        return *db;
    };
    for (int current = 0; current < request.files.size() && !task.cancel->load(); ++current) {
        const auto path = request.files.at(current);
        const auto name = QFileInfo(path).fileName();
        try {
            const auto onStmtFailure = [&](int statementLine, const QString& statementSql, int spanStartLine, const QString& error) {
                fail(name, error, statementLine, statementSql, spanStartLine);
            };
            const bool useStreaming = streamCapable && !(request.transaction && QFileInfo(path).size() <= maxSqlTaskFileBytes);
            SqlFileBatchRunSummary runSummary;
            if (useStreaming) {
                SqlFileStreamOptions streamOpts{maxSqlTaskStreamFileBytes, 2 * 1024 * 1024, 3,
                    request.statementLimit, includes.sqlPlusDirectives, request.encoding};
                runSummary = executeSqlFileStreamedDoubleBuffered(
                    ensureConnected, profile, path, dialect, resultLimits, request.transaction, request.continueOnError,
                    streamOpts, task.cancel, onStmtFailure,
                    [&](std::size_t byteOffset, int attemptedSoFar, int) {
                        const qint64 doneBytes = completed + qMin<qint64>(sizes.at(current), qint64(byteOffset));
                        report(qMin(total, doneBytes), quesail::trText(QStringLiteral("执行 %1（已执行 %2 条）")).arg(name).arg(attemptedSoFar));
                    });
            } else {
                report(completed, quesail::trText(QStringLiteral("读取 %1")).arg(name));
                QString scriptText = request.expandIncludes
                    ? expandSqlFileIncludes(path, request.encoding, includes).sql
                    : readScriptDocument(path, maxSqlTaskFileBytes, request.encoding).text;
                if (request.expandReferences) scriptText = request.expandReferences(scriptText);
                if (includes.sqlPlusDirectives) scriptText = stripOracleSqlPlusDirectives(scriptText, nullptr, dialect);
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
                runSummary = executeSqlFileStatementsBatched(
                    ensureConnected(), profile, source, statements, dialect, resultLimits, inTransaction, request.continueOnError,
                    task.cancel, onStmtFailure,
                    [&](std::size_t byteOffset, int attemptedSoFar, int totalStmts) {
                        const qint64 doneBytes = completed + sizes.at(current) * qint64(byteOffset) / qMax<qint64>(1, qint64(source.size()));
                        report(doneBytes, quesail::trText(QStringLiteral("执行 %1（%2 / %3 条）")).arg(name).arg(attemptedSoFar).arg(totalStmts));
                    });
            }
            attempted += runSummary.attempted;
            succeeded += runSummary.succeeded;
            if (runSummary.cancelled) result.cancelled = true;
        } catch (const std::exception& error) {
            if (!task.cancel->load()) fail(name, QString::fromUtf8(error.what()));
        }
        if (result.cancelled || (failures && (!request.continueOnError || (db && !db->healthy())))) break;
        completed += sizes.at(current);
        report(completed, quesail::trText(QStringLiteral("已处理 %1")).arg(name));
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
    if (failures > errors.size()) errors << quesail::trText(QString("另有 %1 项错误")).arg(failures - errors.size());
    result.error = errors.join("\n\n");
    result.detail = quesail::trText(QString("执行 %1 条，成功 %2 条，错误 %3 项")).arg(attempted).arg(succeeded).arg(failures) +
                    transactionStatus +
                    quesail::trText(QString("\n开始时间：%1 · 结束时间：%2 · 耗时：%3"))
                        .arg(startedStr, finishedStr, formatElapsedDuration(totalTimer.elapsed()));
    if (!failedStatements.isEmpty())
        result.failedSqlExport = formatFailedSqlExport(failedStatements, startedStr, finishedStr);
    if (omitted) {
        const auto notice = quesail::trText(QStringLiteral("已达到失败 SQL 导出上限，另有 %1 条语句未导出，请查看原文件。")).arg(omitted);
        result.detail += "\n" + notice;
        result.failedSqlExport.prepend("-- " + notice + "\n");
    }
    result.payload = attempted > 0;
    return result;
}

MultiTargetScriptReport executeMultiTargetSqlScript(const ConnectionProfile& baseProfile,
                                                    const MultiTargetScriptTask& task,
                                                    const TaskContext& context) {
    MultiTargetScriptReport report;
    QStringList targets;
    targets.reserve(task.targetDatabases.size());
    for (const QString& raw : task.targetDatabases) {
        const QString cleaned = raw.trimmed();
        if (!cleaned.isEmpty() && !targets.contains(cleaned))
            targets.append(cleaned);
    }
    report.totalTargets = targets.size();
    const QString script = task.sql.trimmed();
    if (targets.isEmpty() || script.isEmpty())
        return report;

    const auto dialect = connectionScriptDialect(baseProfile);
    const QByteArray bytes = script.toUtf8();
    const std::string_view sourceView(bytes.constData(), std::size_t(bytes.size()));
    const auto spans = sql::splitStatements(sourceView, dialect,
        {sql::ScriptLimits{}.bytes, std::size_t(std::clamp(task.statementLimit, 1, maxSqlFileStatements))});

    for (int i = 0; i < targets.size(); ++i) {
        if (context.cancel && context.cancel->load()) {
            report.cancelled = true;
            break;
        }
        const QString dbTarget = targets.at(i);
        if (context.report)
            context.report(TaskProgress{i, report.totalTargets, TaskUnit::Items,
                            quesail::trText(QStringLiteral("正在执行目标库：%1")).arg(dbTarget)});

        MultiTargetDatabaseOutcome item;
        item.database = dbTarget;
        QElapsedTimer timer;
        timer.start();

        ConnectionProfile targetProfile = baseProfile;
        targetProfile.database = dbTarget;
        try {
            auto db = connectDatabase(targetProfile);
            bool txOpen = false;
            if (task.transaction && supportsSqlFileTransaction(targetProfile)) {
                check(db->transaction(TransactionAction::Begin, context.cancel));
                txOpen = true;
            }
            bool dbFailed = false;
            for (const auto& span : spans) {
                if (context.cancel && context.cancel->load()) {
                    report.cancelled = true;
                    dbFailed = true;
                    break;
                }
                const auto sourceSql = sql::statementSource(sourceView, span, dialect);
                const QString statement = QString::fromUtf8(sourceSql.data(), int(sourceSql.size())).trimmed();
                if (statement.isEmpty())
                    continue;
                ++item.statementsAttempted;
                const auto outcome = span.compound ? db->executeDefinition(statement, resultLimits, context.cancel)
                                                  : db->execute(statement, resultLimits, context.cancel);
                if (outcome.cancelled || (context.cancel && context.cancel->load())) {
                    report.cancelled = true;
                    dbFailed = true;
                    break;
                }
                if (!outcome.error.isEmpty()) {
                    item.error = outcome.error;
                    dbFailed = true;
                    break;
                }
                ++item.statementsSucceeded;
            }
            if (txOpen) {
                try {
                    db->transaction(dbFailed ? TransactionAction::Rollback : TransactionAction::Commit,
                                    dbFailed ? cancellation() : context.cancel);
                } catch (const std::exception& txErr) {
                    if (item.error.isEmpty())
                        item.error = QString::fromUtf8(txErr.what());
                    dbFailed = true;
                }
            }
            item.succeeded = !dbFailed;
        } catch (const std::exception& err) {
            item.error = QString::fromUtf8(err.what());
            item.succeeded = false;
        }
        item.elapsedMs = timer.elapsed();
        if (item.succeeded)
            ++report.succeededTargets;
        else
            ++report.failedTargets;
        report.outcomes.append(std::move(item));
        if (report.cancelled || (!task.continueOnError && report.failedTargets > 0))
            break;
    }
    if (context.report)
        context.report(TaskProgress{report.outcomes.size(), report.totalTargets, TaskUnit::Items,
                        quesail::trText(QStringLiteral("多库脚本执行完成：%1/%2 成功"))
                            .arg(report.succeededTargets).arg(report.totalTargets)});
    return report;
}

namespace {
bool isStrictlyReadOnlyStatement(std::string_view stmt, const std::vector<sql::Token> &tokens) {
    QVector<QByteArray> words;
    bool hasEqualsSymbol = false;
    for (const auto& tok : tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        const QByteArray raw(stmt.data() + tok.begin, int(tok.end - tok.begin));
        if (tok.kind == sql::TokenKind::Symbol && raw == "=")
            hasEqualsSymbol = true;
        if (tok.kind == sql::TokenKind::Word)
            words.push_back(raw.toUpper());
    }
    if (words.isEmpty())
        return false;

    static const QSet<QByteArray> readOnlyHeads{
        "SELECT", "WITH", "SHOW", "EXPLAIN", "DESCRIBE", "DESC", "VALUES", "PRAGMA"
    };
    const QByteArray& head = words.first();
    if (!readOnlyHeads.contains(head))
        return false;

    if (head == "PRAGMA" && hasEqualsSymbol)
        return false;

    static const QSet<QByteArray> unsafeKeywords{
        "INSERT", "UPDATE", "DELETE", "MERGE", "REPLACE", "DROP", "ALTER",
        "CREATE", "TRUNCATE", "GRANT", "REVOKE", "CALL", "EXEC", "EXECUTE", "INTO"
    };
    for (int i = 1; i < words.size(); ++i) {
        if (unsafeKeywords.contains(words.at(i)))
            return false;
    }
    return true;
}
} // namespace

ParallelQueryBatchPlan planParallelReadOnlyBatch(DatabaseKind kind,
                                                 const QString& script,
                                                 int maxConcurrency) {
    ParallelQueryBatchPlan plan;
    const QString trimmed = script.trimmed();
    if (trimmed.isEmpty()) {
        plan.fallbackReason = QStringLiteral("脚本为空");
        return plan;
    }

    const sql::Dialect dialect = scriptDialect(kind);
    const QByteArray bytes = script.toUtf8();
    const std::string_view sourceView(bytes.constData(), std::size_t(bytes.size()));
    const auto spans = sql::splitStatements(sourceView, dialect, sql::ScriptLimits{});

    plan.statements.reserve(int(spans.size()));
    for (const auto& span : spans) {
        const auto view = sql::statementSource(sourceView, span, dialect);
        const QString stmt = QString::fromUtf8(view.data(), int(view.size())).trimmed();
        if (!stmt.isEmpty())
            plan.statements.append(stmt);
    }

    if (plan.statements.size() < 2) {
        plan.recommendedWorkers = 1;
        plan.fallbackReason = QStringLiteral("仅包含单条语句，无需并行执行");
        return plan;
    }

    for (int i = 0; i < plan.statements.size(); ++i) {
        const QByteArray stmtBytes = plan.statements.at(i).toUtf8();
        const std::string_view stmt(stmtBytes.constData(), std::size_t(stmtBytes.size()));
        if (!isStrictlyReadOnlyStatement(stmt, sql::lex(stmt, dialect).tokens)) {
            plan.eligibleForParallel = false;
            plan.recommendedWorkers = 1;
            plan.fallbackReason = quesail::trText(QStringLiteral("第 %1 条语句包含写入、DDL 或会话状态变更，需按顺序执行")).arg(i + 1);
            return plan;
        }
    }

    plan.eligibleForParallel = true;
    const int cappedConcurrency = std::clamp(maxConcurrency, 1, 8);
    plan.recommendedWorkers = std::clamp(int(plan.statements.size()), 1, cappedConcurrency);
    return plan;
}

SqlFilePreflightSummary inspectSqlFilePreflight(const QString& filePath,
                                                DatabaseKind kind,
                                                int maxPreviewStatements) {
    SqlFilePreflightSummary summary;
    summary.filePath = filePath;
    try {
        const ScriptDocument doc = readScriptDocument(filePath, maxSqlTaskFileBytes);
        summary.filePath = doc.path;
        summary.byteSize = doc.byteSize;
        summary.encoding = doc.encoding;

        const sql::Dialect dialect = scriptDialect(kind);
        const QByteArray bytes = doc.text.toUtf8();
        const std::string_view sourceView(bytes.constData(), std::size_t(bytes.size()));
        const auto spans = sql::splitStatements(sourceView, dialect, {maxSqlTaskFileBytes, maxSqlFileStatements});
        const int previewLimit = std::clamp(maxPreviewStatements, 0, 20);
        for (const auto& span : spans) {
            const auto view = sql::statementSource(sourceView, span, dialect);
            ++summary.statementCount;
            if (summary.previewStatements.size() < previewLimit)
                summary.previewStatements.append(QString::fromUtf8(view.data(), int(view.size())).trimmed().left(240));
            if (summary.hasClientDirectives && summary.hasWriteOrDdl) continue;

            const auto lexical = sql::statementLexicalDialect(dialect, span);
            const auto tokens = sql::lex(view, lexical).tokens;
            if (!summary.hasClientDirectives)
                summary.hasClientDirectives = fileClientCommand(view, lexical, tokens) != ClientCommand::None;
            if (!summary.hasWriteOrDdl)
                summary.hasWriteOrDdl = !isStrictlyReadOnlyStatement(view, tokens);
        }
    } catch (const std::exception& e) {
        summary.error = QString::fromUtf8(e.what());
    }
    return summary;
}

SqlFileScanStats scanSqlFileStats(const QString& filePath, const Cancellation& cancel) {
    SqlFileScanStats stats;
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
        stats.error = quesail::trText(QStringLiteral("找不到 SQL 文件：%1")).arg(filePath);
        return stats;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        stats.error = quesail::trText(QStringLiteral("无法读取 SQL 文件：%1")).arg(file.errorString());
        return stats;
    }

    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;
    bool pendingDash = false;
    bool pendingSlash = false;
    bool pendingStar = false;
    bool escapeNext = false;
    bool hasTokenInStmt = false;
    unsigned char lastByte = '\n';

    while (!file.atEnd()) {
        if (cancel && cancel->load()) {
            stats.cancelled = true;
            return stats;
        }
        const QByteArray chunk = file.read(64 * 1024);
        if (chunk.isEmpty())
            break;
        stats.totalBytes += chunk.size();
        for (int i = 0; i < chunk.size(); ++i) {
            const unsigned char ch = static_cast<unsigned char>(chunk.at(i));
            lastByte = ch;
            if (ch == '\n')
                ++stats.lineCount;

            if (inLineComment) {
                if (ch == '\n')
                    inLineComment = false;
                continue;
            }
            if (inBlockComment) {
                if (pendingStar && ch == '/') {
                    inBlockComment = false;
                    pendingStar = false;
                } else {
                    pendingStar = (ch == '*');
                }
                continue;
            }
            if (inSingle) {
                if (escapeNext) {
                    escapeNext = false;
                } else if (ch == '\\') {
                    escapeNext = true;
                } else if (ch == '\'') {
                    inSingle = false;
                }
                continue;
            }
            if (inDouble) {
                if (ch == '"')
                    inDouble = false;
                continue;
            }
            if (inBacktick) {
                if (ch == '`')
                    inBacktick = false;
                continue;
            }

            if (pendingDash) {
                pendingDash = false;
                if (ch == '-') {
                    inLineComment = true;
                    continue;
                }
                hasTokenInStmt = true;
            }
            if (pendingSlash) {
                pendingSlash = false;
                if (ch == '*') {
                    inBlockComment = true;
                    pendingStar = false;
                    continue;
                }
                hasTokenInStmt = true;
            }

            if (ch == '-') {
                pendingDash = true;
            } else if (ch == '/') {
                pendingSlash = true;
            } else if (ch == '\'') {
                inSingle = true;
                hasTokenInStmt = true;
            } else if (ch == '"') {
                inDouble = true;
                hasTokenInStmt = true;
            } else if (ch == '`') {
                inBacktick = true;
                hasTokenInStmt = true;
            } else if (ch == ';') {
                if (hasTokenInStmt) {
                    ++stats.statementCount;
                    hasTokenInStmt = false;
                }
            } else if (ch > ' ') {
                hasTokenInStmt = true;
            }
        }
    }

    if (stats.totalBytes > 0 && lastByte != '\n')
        ++stats.lineCount;
    if (pendingDash || pendingSlash)
        hasTokenInStmt = true;
    if (hasTokenInStmt)
        ++stats.statementCount;
    return stats;
}

QueryPreflightWarning inspectSelectPerformanceRisk(const QString& sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression selectStartRe(QStringLiteral("\\A\\s*SELECT\\b"),
                                                  QRegularExpression::CaseInsensitiveOption);
    if (!selectStartRe.match(trimmed).hasMatch())
        return {};

    static const QRegularExpression limitRe(
        QStringLiteral("\\b(?:LIMIT\\s+\\d+|FETCH\\s+(?:FIRST|NEXT)\\b|ROWNUM\\s*<=?)\\b|\\bSELECT\\s+TOP\\s+\\d+\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (limitRe.match(trimmed).hasMatch())
        return {};

    static const QRegularExpression crossJoinRe(QStringLiteral("\\bCROSS\\s+JOIN\\b"),
                                                QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression anyJoinRe(QStringLiteral("\\bJOIN\\b"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression whereRe(QStringLiteral("\\bWHERE\\b"),
                                            QRegularExpression::CaseInsensitiveOption);
    if (crossJoinRe.match(trimmed).hasMatch() ||
        (anyJoinRe.match(trimmed).hasMatch() && !whereRe.match(trimmed).hasMatch())) {
        return {true,
                QStringLiteral("UNBOUNDED_JOIN"),
                QStringLiteral("Query joins tables without a WHERE predicate or row limit and may take excessive time.")};
    }
    return {};
}

SqlFileBootstrapPlan planSqlFileDatabaseBootstrap(DatabaseKind kind,
                                                  const QString& sqlFilePath,
                                                  const QString& targetNameOrDir) {
    SqlFileBootstrapPlan plan;
    plan.kind = kind;
    const QString trimmedPath = sqlFilePath.trimmed();
    plan.sqlFilePath = trimmedPath;
    if (!supportsSqlFileTasks(kind)) {
        plan.error = QStringLiteral("当前数据库类型不支持通过 SQL 文件一键初始化数据库。");
        return plan;
    }
    if (trimmedPath.isEmpty()) {
        plan.error = QStringLiteral("请先选择用于初始化的 SQL 文件。");
        return plan;
    }

    const QFileInfo fi(trimmedPath);
    const QString stem = fi.completeBaseName().trimmed();
    auto sanitizeDbIdentifier = [](const QString& raw) {
        QString out;
        out.reserve(raw.size());
        for (QChar ch : raw.trimmed()) {
            if (ch.isLetterOrNumber() || ch == QLatin1Char('_'))
                out.append(ch);
            else
                out.append(QLatin1Char('_'));
        }
        while (out.contains(QStringLiteral("__")))
            out.replace(QStringLiteral("__"), QStringLiteral("_"));
        while (out.startsWith(QLatin1Char('_')))
            out.remove(0, 1);
        while (out.endsWith(QLatin1Char('_')))
            out.chop(1);
        if (out.isEmpty())
            out = QStringLiteral("quesail_init_db");
        if (out.at(0).isDigit())
            out.prepend(QStringLiteral("db_"));
        return out;
    };

    const QString rawTarget = targetNameOrDir.trimmed();
    if (kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb) {
        const QString defaultExt = kind == DatabaseKind::DuckDb
            ? QStringLiteral(".duckdb")
            : QStringLiteral(".db");
        const QString baseDbName = sanitizeDbIdentifier(stem);
        if (rawTarget.endsWith(QStringLiteral(".db"), Qt::CaseInsensitive) ||
            rawTarget.endsWith(QStringLiteral(".sqlite"), Qt::CaseInsensitive) ||
            rawTarget.endsWith(QStringLiteral(".sqlite3"), Qt::CaseInsensitive) ||
            rawTarget.endsWith(QStringLiteral(".duckdb"), Qt::CaseInsensitive)) {
            plan.sqliteFilePath = QDir::cleanPath(rawTarget);
            plan.databaseName = sanitizeDbIdentifier(QFileInfo(plan.sqliteFilePath).completeBaseName());
        } else if (!rawTarget.isEmpty()) {
            plan.sqliteFilePath = QDir(rawTarget).filePath(baseDbName + defaultExt);
            plan.databaseName = baseDbName;
        } else {
            plan.sqliteFilePath = fi.dir().filePath(baseDbName + defaultExt);
            plan.databaseName = baseDbName;
        }
        plan.valid = true;
        return plan;
    }

    const QString dbName = sanitizeDbIdentifier(rawTarget.isEmpty() ? stem : rawTarget);
    plan.databaseName = dbName;
    const QString quoted = quoteIdentifier(dbName, kind);
    if (isMySqlFamily(kind)) {
        plan.createDatabaseSql =
            QStringLiteral("CREATE DATABASE %1 CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;").arg(quoted);
    } else {
        plan.createDatabaseSql = QStringLiteral("CREATE DATABASE %1;").arg(quoted);
    }
    plan.valid = true;
    return plan;
}

SqlFileLaunchDecision decideSqlFileExecutionTarget(bool userRequestedNewTab,
                                                   qint64 fileSizeBytes,
                                                   int fileCount,
                                                   qint64 maxInteractiveTabBytes) {
    SqlFileLaunchDecision decision;
    const qint64 budget = qBound(64LL * 1024, maxInteractiveTabBytes, 64LL * 1024 * 1024);
    decision.openInNewTabAllowed =
        (fileCount == 1 && fileSizeBytes >= 0 && fileSizeBytes <= budget);

    if (userRequestedNewTab && decision.openInNewTabAllowed) {
        decision.target = SqlFileExecutionTarget::NewQueryTab;
        decision.reason = QStringLiteral("将在新查询标签页中打开并执行该 SQL 文件。");
        return decision;
    }

    decision.target = SqlFileExecutionTarget::BackgroundTask;
    if (fileCount != 1) {
        decision.reason = QStringLiteral("多文件批量执行需在后台任务队列顺序执行。");
    } else if (fileSizeBytes < 0 || fileSizeBytes > budget) {
        decision.reason = QStringLiteral("SQL 文件体积超过交互标签页上限，将改用后台流式任务执行。");
    } else {
        decision.reason = QStringLiteral("按默认后台任务方式执行 SQL 文件。");
    }
    return decision;
}

SqlScriptProgressState computeSqlScriptProgress(int completedStatements,
                                                  int totalStatements,
                                                  int currentLine,
                                                  const QString& currentStatement) {
    SqlScriptProgressState state;
    state.totalStatements = qMax(0, totalStatements);
    state.completedStatements = qBound(0, completedStatements,
                                       state.totalStatements > 0 ? state.totalStatements : INT_MAX);
    state.currentLine = qMax(0, currentLine);
    if (state.totalStatements > 0)
        state.percent = qBound(0.0, (double(state.completedStatements) * 100.0) / double(state.totalStatements), 100.0);

    QString preview = currentStatement.simplified();
    if (preview.size() > 120)
        preview = preview.left(117) + QStringLiteral("...");
    state.currentPreview = preview;
    return state;
}

bool shouldBypassStandardSplitForRoutineScript(DatabaseKind kind,
                                               const QString& scriptSql) {
    Q_UNUSED(kind);
    QString trimmed = scriptSql.trimmed();
    while (trimmed.startsWith(QLatin1String("--")) || trimmed.startsWith(QLatin1String("/*"))) {
        if (trimmed.startsWith(QLatin1String("--"))) {
            const int nl = trimmed.indexOf(QLatin1Char('\n'));
            if (nl < 0)
                return false;
            trimmed = trimmed.mid(nl + 1).trimmed();
        } else {
            const int end = trimmed.indexOf(QStringLiteral("*/"));
            if (end < 0)
                return false;
            trimmed = trimmed.mid(end + 2).trimmed();
        }
    }

    static const QRegularExpression kRoutineStartRe(
        QStringLiteral("^(?:CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:DEFINER\\s*=\\s*\\S+\\s+)?(?:PROCEDURE|FUNCTION|PACKAGE|TRIGGER|TYPE)|DECLARE\\b|BEGIN\\b|DO\\s+(?:\\$[^$]*\\$|'))"),
        QRegularExpression::CaseInsensitiveOption);
    return kRoutineStartRe.match(trimmed).hasMatch();
}

DroppedSqlImportQueue classifyDroppedSqlImportPaths(const QStringList& droppedPaths,
                                                    int maxFiles) {
    DroppedSqlImportQueue queue;
    const int cap = qBound(1, maxFiles, 500);
    QSet<QString> seen;

    for (const QString& raw : droppedPaths) {
        if (queue.sqlFiles.size() + queue.zipArchives.size() >= cap)
            break;
        const QString clean = QDir::cleanPath(raw.trimmed());
        if (clean.isEmpty() || clean == QLatin1String(".") || seen.contains(clean))
            continue;
        seen.insert(clean);

        const QString lower = clean.toLower();
        if (lower.endsWith(QLatin1String(".sql")) || lower.endsWith(QLatin1String(".ddl")))
            queue.sqlFiles.append(clean);
        else if (lower.endsWith(QLatin1String(".zip")))
            queue.zipArchives.append(clean);
        else
            queue.ignoredFiles.append(clean);
    }
    return queue;
}

LargeSqlScriptExecutionPlan planLargeSqlScriptExecution(qint64 scriptBytes,
                                                        int estimatedStatements) {
    LargeSqlScriptExecutionPlan plan;
    const qint64 bytes = qMax<qint64>(0, scriptBytes);
    const int stmts = qMax(0, estimatedStatements);

    if (bytes >= 8LL * 1024 * 1024 || stmts >= 10000) {
        plan.batchStatementCount = 500;
        plan.disablePerStatementUiEcho = true;
        plan.disableLiveEditorFolding = true;
        plan.maxBufferedResultBytes = 8LL * 1024 * 1024;
    } else if (bytes >= 2LL * 1024 * 1024 || stmts >= 2000) {
        plan.batchStatementCount = 200;
        plan.disablePerStatementUiEcho = true;
        plan.disableLiveEditorFolding = true;
        plan.maxBufferedResultBytes = 12LL * 1024 * 1024;
    } else if (bytes >= 512LL * 1024 || stmts >= 500) {
        plan.batchStatementCount = 100;
        plan.disablePerStatementUiEcho = false;
        plan.disableLiveEditorFolding = false;
        plan.maxBufferedResultBytes = 16LL * 1024 * 1024;
    }
    return plan;
}

StatementSpan resolveCurrentStatementSpanWithTrailingSemicolon(const QString& sql,
                                                                 int cursorOffset) {
    StatementSpan empty;
    if (sql.isEmpty())
        return empty;

    const int clampedCursor = qBound(0, cursorOffset, sql.size());
    QVector<StatementSpan> spans;

    int stmtStart = 0;
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    auto pushSpan = [&spans, &sql](int rawStart, int rawEndExclusive) {
        int s = rawStart;
        int e = rawEndExclusive;
        while (s < e && sql.at(s).isSpace())
            ++s;
        while (e > s && sql.at(e - 1).isSpace())
            --e;
        if (e > s)
            spans.append({s, e - s, true});
    };

    const int n = sql.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();

        if (inLineComment) {
            if (c == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (c == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                ++i;
            } else if (c == QLatin1Char('\\') && !next.isNull()) {
                ++i;
            } else if (c == QLatin1Char('\'')) {
                inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('"') && next == QLatin1Char('"')) {
                ++i;
            } else if (c == QLatin1Char('"')) {
                inDouble = false;
            }
            continue;
        }
        if (inBacktick) {
            if (c == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }

        if (c == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('\'')) {
            inSingle = true;
            continue;
        }
        if (c == QLatin1Char('"')) {
            inDouble = true;
            continue;
        }
        if (c == QLatin1Char('`')) {
            inBacktick = true;
            continue;
        }
        if (c == QLatin1Char(';')) {
            pushSpan(stmtStart, i);
            stmtStart = i + 1;
        }
    }
    if (stmtStart < n)
        pushSpan(stmtStart, n);

    if (spans.isEmpty())
        return empty;

    // 1. Direct hit inside span OR on/immediately after trailing semicolon (whitespace only between span end and cursor)
    for (int i = 0; i < spans.size(); ++i) {
        const StatementSpan& sp = spans.at(i);
        const int spEnd = sp.start + sp.length;
        if (clampedCursor >= sp.start && clampedCursor <= spEnd)
            return sp;

        // Check if clampedCursor sits right after a trailing ';' separated only by whitespace/semicolon from spEnd
        int nextBoundary = (i + 1 < spans.size()) ? spans.at(i + 1).start : n;
        if (clampedCursor > spEnd && clampedCursor <= nextBoundary) {
            bool onlySemiOrSpace = true;
            for (int k = spEnd; k < clampedCursor; ++k) {
                const QChar ch = sql.at(k);
                if (!ch.isSpace() && ch != QLatin1Char(';')) {
                    onlySemiOrSpace = false;
                    break;
                }
            }
            if (onlySemiOrSpace)
                return sp;
        }
    }

    // 2. Leading whitespace before first statement
    if (clampedCursor <= spans.first().start)
        return spans.first();

    return spans.last();
}

QStringList splitDelimitedImportLine(const QString& line,
                                     const QString& multiCharDelimiter,
                                     QChar quoteChar) {
    QStringList fields;
    const QString delim = multiCharDelimiter.isEmpty() ? QStringLiteral(",") : multiCharDelimiter;
    QString current;
    bool inQuote = false;
    const int n = line.size();
    const int dlen = delim.size();
    for (int i = 0; i < n;) {
        const QChar ch = line.at(i);
        if (ch == quoteChar) {
            if (inQuote && i + 1 < n && line.at(i + 1) == quoteChar) {
                current.append(quoteChar);
                i += 2;
                continue;
            }
            inQuote = !inQuote;
            ++i;
            continue;
        }
        if (!inQuote && i + dlen <= n && QStringView(line).mid(i, dlen) == delim) {
            fields.append(current);
            current.clear();
            i += dlen;
            continue;
        }
        current.append(ch);
        ++i;
    }
    fields.append(current);
    return fields;
}

QVector<QStringList> parseTsvImportRows(const QString& content) {
    QVector<QStringList> rows;
    if (content.isEmpty())
        return rows;
    QString normalized = content;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList rawLines = normalized.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    for (int i = 0; i < rawLines.size(); ++i) {
        const QString& ln = rawLines.at(i);
        if (ln.isEmpty() && i == rawLines.size() - 1)
            continue;
        rows.append(ln.split(QLatin1Char('\t'), Qt::KeepEmptyParts));
    }
    return rows;
}

QString buildImportUpsertSql(DatabaseKind kind,
                             const QString& tableSql,
                             const QStringList& columns,
                             const QStringList& keyColumns,
                             const QStringList& valueLiterals) {
    if (tableSql.trimmed().isEmpty() || columns.isEmpty() || columns.size() != valueLiterals.size())
        return {};
    auto qIdent = [kind](QString id) {
        id = id.trimmed();
        if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB) {
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QLatin1Char('`') + id + QLatin1Char('`');
        }
        if (kind == DatabaseKind::SQLServer) {
            id.replace(QLatin1Char(']'), QStringLiteral("]]"));
            return QLatin1Char('[') + id + QLatin1Char(']');
        }
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };

    QStringList qCols;
    for (const QString& c : columns)
        qCols << qIdent(c);
    QStringList qKeys;
    QSet<QString> keySet;
    for (const QString& k : keyColumns) {
        if (!k.trimmed().isEmpty()) {
            qKeys << qIdent(k);
            keySet.insert(k.trimmed().toLower());
        }
    }
    if (qKeys.isEmpty())
        qKeys << qCols.first();

    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB) {
        QStringList updates;
        for (int i = 0; i < columns.size(); ++i) {
            if (!keySet.contains(columns.at(i).trimmed().toLower()))
                updates << QStringLiteral("%1 = VALUES(%1)").arg(qCols.at(i));
        }
        if (updates.isEmpty())
            updates << QStringLiteral("%1 = VALUES(%1)").arg(qCols.first());
        return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4;")
            .arg(tableSql.trimmed(), qCols.join(QStringLiteral(", ")),
                 valueLiterals.join(QStringLiteral(", ")), updates.join(QStringLiteral(", ")));
    }

    if (kind == DatabaseKind::SQLServer || kind == DatabaseKind::Oracle) {
        QStringList srcSelects;
        for (int i = 0; i < columns.size(); ++i)
            srcSelects << QStringLiteral("%1 AS %2").arg(valueLiterals.at(i), qCols.at(i));
        const QString fromDual = (kind == DatabaseKind::Oracle) ? QStringLiteral(" FROM DUAL") : QString();
        QStringList onConds;
        for (const QString& k : qKeys)
            onConds << QStringLiteral("t.%1 = s.%1").arg(k);
        QStringList updates;
        QStringList srcVals;
        for (int i = 0; i < qCols.size(); ++i) {
            srcVals << QStringLiteral("s.%1").arg(qCols.at(i));
            if (!keySet.contains(columns.at(i).trimmed().toLower()))
                updates << QStringLiteral("t.%1 = s.%1").arg(qCols.at(i));
        }
        if (updates.isEmpty())
            updates << QStringLiteral("t.%1 = s.%1").arg(qCols.first());
        return QStringLiteral(
            "MERGE INTO %1 t USING (SELECT %2%3) s ON (%4) "
            "WHEN MATCHED THEN UPDATE SET %5 "
            "WHEN NOT MATCHED THEN INSERT (%6) VALUES (%7);")
            .arg(tableSql.trimmed(), srcSelects.join(QStringLiteral(", ")), fromDual,
                 onConds.join(QStringLiteral(" AND ")), updates.join(QStringLiteral(", ")),
                 qCols.join(QStringLiteral(", ")), srcVals.join(QStringLiteral(", ")));
    }

    QStringList updates;
    for (int i = 0; i < columns.size(); ++i) {
        if (!keySet.contains(columns.at(i).trimmed().toLower()))
            updates << QStringLiteral("%1 = EXCLUDED.%1").arg(qCols.at(i));
    }
    const QString conflictClause = updates.isEmpty()
        ? QStringLiteral("ON CONFLICT (%1) DO NOTHING").arg(qKeys.join(QStringLiteral(", ")))
        : QStringLiteral("ON CONFLICT (%1) DO UPDATE SET %2")
              .arg(qKeys.join(QStringLiteral(", ")), updates.join(QStringLiteral(", ")));
    return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) %4;")
        .arg(tableSql.trimmed(), qCols.join(QStringLiteral(", ")),
             valueLiterals.join(QStringLiteral(", ")), conflictClause);
}

QString formatSqlServerUnicodeImportLiteral(const QString& value, bool isUnicodeColumn) {
    QString esc = value;
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return isUnicodeColumn ? QStringLiteral("N'%1'").arg(esc)
                           : QStringLiteral("'%1'").arg(esc);
}

StreamingJsonImportPlan planStreamingJsonImport(qint64 fileBytes,
                                                qint64 memoryBudgetBytes) {
    StreamingJsonImportPlan plan;
    plan.totalBytes = qMax<qint64>(0, fileBytes);
    const qint64 budget = qBound<qint64>(qint64(1024) * 1024, memoryBudgetBytes, qint64(128) * 1024 * 1024);
    plan.chunkBytes = budget;
    plan.requiresStreaming = (plan.totalBytes > 64LL * 1024 * 1024);
    if (plan.totalBytes > 0)
        plan.estimatedChunks = static_cast<int>((plan.totalBytes + budget - 1) / budget);
    return plan;
}

QString stripTrailingCommentsAfterSemicolon(const QString& sql) {
    int lastSemi = -1;
    bool inSingle = false;
    bool inDouble = false;
    bool inLine = false;
    bool inBlock = false;
    const int n = sql.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (inLine) {
            if (ch == QLatin1Char('\n')) inLine = false;
            continue;
        }
        if (inBlock) {
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlock = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) ++i;
                else inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) ++i;
                else inDouble = false;
            }
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) { inLine = true; ++i; continue; }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) { inBlock = true; ++i; continue; }
        if (ch == QLatin1Char('\'')) { inSingle = true; continue; }
        if (ch == QLatin1Char('"')) { inDouble = true; continue; }
        if (ch == QLatin1Char(';')) lastSemi = i;
    }
    if (lastSemi < 0)
        return sql;

    const QString tail = sql.mid(lastSemi + 1);
    int k = 0;
    const int tn = tail.size();
    while (k < tn) {
        const QChar c = tail.at(k);
        if (c.isSpace()) {
            ++k;
            continue;
        }
        if (c == QLatin1Char('-') && k + 1 < tn && tail.at(k + 1) == QLatin1Char('-')) {
            while (k < tn && tail.at(k) != QLatin1Char('\n'))
                ++k;
            continue;
        }
        if (c == QLatin1Char('/') && k + 1 < tn && tail.at(k + 1) == QLatin1Char('*')) {
            k += 2;
            while (k + 1 < tn && !(tail.at(k) == QLatin1Char('*') && tail.at(k + 1) == QLatin1Char('/')))
                ++k;
            k = qMin(tn, k + 2);
            continue;
        }
        // Real SQL token exists after last semicolon -> keep intact
        return sql;
    }
    return sql.left(lastSemi + 1);
}

QStringList splitSqlScriptByBlankLines(const QString& sql) {
    QString normalized = sql;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QStringList blocks;
    QStringList current;
    bool inSingle = false;
    bool inBlockComment = false;

    for (const QString& line : lines) {
        if (!inSingle && !inBlockComment && line.trimmed().isEmpty()) {
            if (!current.isEmpty()) {
                const QString joined = current.join(QLatin1Char('\n')).trimmed();
                if (!joined.isEmpty())
                    blocks.append(joined);
                current.clear();
            }
            continue;
        }
        current.append(line);
        const int ln = line.size();
        for (int i = 0; i < ln; ++i) {
            const QChar c = line.at(i);
            const QChar next = (i + 1 < ln) ? line.at(i + 1) : QChar();
            if (inBlockComment) {
                if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                    inBlockComment = false;
                    ++i;
                }
            } else if (inSingle) {
                if (c == QLatin1Char('\'')) {
                    if (next == QLatin1Char('\'')) ++i;
                    else inSingle = false;
                }
            } else {
                if (c == QLatin1Char('-') && next == QLatin1Char('-'))
                    break;
                if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
                    inBlockComment = true;
                    ++i;
                } else if (c == QLatin1Char('\'')) {
                    inSingle = true;
                }
            }
        }
    }
    if (!current.isEmpty()) {
        const QString joined = current.join(QLatin1Char('\n')).trimmed();
        if (!joined.isEmpty())
            blocks.append(joined);
    }
    return blocks;
}

QVector<CsvImportValidationIssue> validateCsvImportRowWidths(const QString& csvContent,
                                                             const QString& delimiter) {
    QVector<CsvImportValidationIssue> issues;
    QString norm = csvContent;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = norm.split(QLatin1Char('\n'));
    int expected = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString& ln = lines.at(i);
        if (ln.trimmed().isEmpty())
            continue;
        const QStringList cols = splitDelimitedImportLine(ln, delimiter);
        if (expected < 0) {
            expected = cols.size();
            continue;
        }
        if (cols.size() != expected) {
            CsvImportValidationIssue issue;
            issue.lineNumber = i + 1;
            issue.expectedColumns = expected;
            issue.actualColumns = cols.size();
            issue.message = quesail::trText(QStringLiteral("第 %1 行列数不一致：期望 %2 列，实际 %3 列。"))
                                .arg(i + 1)
                                .arg(expected)
                                .arg(cols.size());
            issues.append(issue);
        }
    }
    return issues;
}

QStringList splitResilientDumpSqlStatements(const QString& rawScript) {
    QString text = rawScript;
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    QStringList out;
    QString current;
    QString delimiter = QStringLiteral(";");
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inBlockComment = false;
    bool inLineComment = false;
    bool hasSql = false;
    const auto flush = [&] {
        // Keep leading comments on the next statement, but never dispatch
        // a standalone dump banner or the trailing comment after a delimiter.
        // An unterminated block must still reach the caller for diagnostics.
        if (hasSql || inBlockComment) out << current.trimmed();
        current.clear();
        hasSql = false;
    };
    const int n = text.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = text.at(i);
        const QChar next = (i + 1 < n) ? text.at(i + 1) : QChar();
        if (!inSingle && !inDouble && !inBacktick && !inBlockComment && !inLineComment &&
            (i == 0 || text.at(i - 1) == QLatin1Char('\n'))) {
            const int nl = text.indexOf(QLatin1Char('\n'), i);
            const QString line = (nl < 0 ? text.mid(i) : text.mid(i, nl - i)).trimmed();
            if (line.startsWith(QLatin1String("DELIMITER "), Qt::CaseInsensitive)) {
                flush();
                const QString nextDelim = line.mid(10).trimmed();
                if (!nextDelim.isEmpty())
                    delimiter = nextDelim;
                if (nl < 0)
                    break;
                i = nl;
                continue;
            }
        }
        if (inLineComment) {
            current.append(ch);
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            current.append(ch);
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                current.append(next);
                ++i;
                inBlockComment = false;
            }
            continue;
        }
        if (inSingle) {
            current.append(ch);
            if (ch == QLatin1Char('\\') && i + 1 < n) {
                current.append(text.at(++i));
            } else if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) {
                    current.append(next);
                    ++i;
                } else {
                    inSingle = false;
                }
            }
            continue;
        }
        if (inDouble) {
            current.append(ch);
            if (ch == QLatin1Char('\\') && i + 1 < n) {
                current.append(text.at(++i));
            } else if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    current.append(next);
                    ++i;
                } else {
                    inDouble = false;
                }
            }
            continue;
        }
        if (inBacktick) {
            current.append(ch);
            if (ch == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-') &&
            (i + 2 == n || sql::detail::mySqlCommentSeparator(text.at(i + 2).unicode()))) {
            inLineComment = true;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('#')) {
            inLineComment = true;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            // Preserve vendor conditional SQL for the caller's validation.
            if (i + 2 < n && (text.at(i + 2) == '!' ||
                ((text.at(i + 2) == 'M' || text.at(i + 2) == 'T') &&
                 i + 3 < n && text.at(i + 3) == '!'))) hasSql = true;
            inBlockComment = true;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            hasSql = true;
            inSingle = true;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"')) {
            hasSql = true;
            inDouble = true;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('`')) {
            hasSql = true;
            inBacktick = true;
            current.append(ch);
            continue;
        }
        if (delimiter.size() >= 1 && i + delimiter.size() <= n &&
            QStringView(text).mid(i, delimiter.size()) == delimiter) {
            flush();
            i += delimiter.size() - 1;
            continue;
        }
        if (!ch.isSpace()) hasSql = true;
        current.append(ch);
    }
    flush();
    return out;
}

QStringList splitSqliteStatementsPreservingEscapedQuotes(const QString& sql) {
    QStringList out;
    QString cur;
    bool inSingle = false;
    bool inDouble = false;
    bool inBracket = false;
    bool inLineComment = false;
    bool inBlockComment = false;
    const int n = sql.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (inLineComment) {
            cur.append(ch);
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            cur.append(ch);
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                cur.append(next);
                ++i;
                inBlockComment = false;
            }
            continue;
        }
        if (inSingle) {
            cur.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) {
                    cur.append(next);
                    ++i;
                } else {
                    inSingle = false;
                }
            }
            continue;
        }
        if (inDouble) {
            cur.append(ch);
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    cur.append(next);
                    ++i;
                } else {
                    inDouble = false;
                }
            }
            continue;
        }
        if (inBracket) {
            cur.append(ch);
            if (ch == QLatin1Char(']'))
                inBracket = false;
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inSingle = true;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inDouble = true;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('[')) {
            inBracket = true;
            cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char(';')) {
            const QString s = cur.trimmed();
            if (!s.isEmpty())
                out << s;
            cur.clear();
            continue;
        }
        cur.append(ch);
    }
    const QString rem = cur.trimmed();
    if (!rem.isEmpty())
        out << rem;
    return out;
}
}
