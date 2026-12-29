// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cli_ci_commands.hpp"
#include "cli_governance_commands.hpp"

#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/result_profiler.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/persistent_lineage_index.hpp"
#include "quesail/sql/optimizer/dag_extractor.hpp"
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/version.hpp"

#include <QCommandLineParser>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <cstdio>

namespace quesail::cli {
namespace {

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

void writeOut(const QByteArray &bytes, QByteArray *capture, FILE *stream) {
    if (capture) {
        capture->append(bytes);
        return;
    }
    if (!bytes.isEmpty()) {
        std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
        std::fflush(stream);
    }
}

void writeJson(const QJsonObject &obj, QByteArray *capture, FILE *stream) {
    QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (!bytes.endsWith('\n'))
        bytes.append('\n');
    writeOut(bytes, capture, stream);
}

int emitError(const QString &code, const QString &message, QByteArray *errOut) {
    const QJsonObject obj{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QJsonObject{
            {QStringLiteral("code"), code},
            {QStringLiteral("message"), message}
        }}
    };
    writeJson(obj, errOut, stderr);
    return 1;
}

QString readTextFile(const QString &path, QString *errorOut) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = f.errorString();
        return {};
    }
    constexpr qint64 kMaxBytes = 16LL * 1024 * 1024;
    if (f.size() > kMaxBytes) {
        if (errorOut)
            *errorOut = QStringLiteral("File exceeds 16 MiB limit.");
        return {};
    }
    return QString::fromUtf8(f.readAll());
}

QString readStdinText(QString *errorOut) {
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("Could not open stdin.");
        return {};
    }
    constexpr qint64 kMaxBytes = 4LL * 1024 * 1024;
    const QByteArray bytes = in.read(kMaxBytes + 1);
    if (qint64(bytes.size()) > kMaxBytes) {
        if (errorOut)
            *errorOut = QStringLiteral("Standard input exceeds 4 MiB limit.");
        return {};
    }
    return QString::fromUtf8(bytes);
}

sc::Dialect parseDialectOrDefault(const QString &raw, bool *ok = nullptr) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        if (ok) *ok = true;
        return sc::Dialect::PostgreSQL;
    }
    const auto parsed = sc::parseDialect(trimmed.toStdString());
    if (parsed.has_value()) {
        if (ok) *ok = true;
        return *parsed;
    }
    if (ok) *ok = false;
    return sc::Dialect::PostgreSQL;
}

QString severityName(sc::DiagnosticSeverity sev) {
    switch (sev) {
    case sc::DiagnosticSeverity::Error: return QStringLiteral("error");
    case sc::DiagnosticSeverity::Warning: return QStringLiteral("warning");
    case sc::DiagnosticSeverity::Info: return QStringLiteral("note");
    case sc::DiagnosticSeverity::Hint:
    default: return QStringLiteral("note");
    }
}

QString sarifLevel(sc::DiagnosticSeverity sev) {
    switch (sev) {
    case sc::DiagnosticSeverity::Error: return QStringLiteral("error");
    case sc::DiagnosticSeverity::Warning: return QStringLiteral("warning");
    case sc::DiagnosticSeverity::Info:
    case sc::DiagnosticSeverity::Hint:
    default: return QStringLiteral("note");
    }
}

// RFC 4180 compliant minimal CSV parser (bounded row count).
QueryResult parseCsvToQueryResult(const QString &csvText, const QString &title, int maxRows = 100000) {
    QueryResult result;
    result.title = title;
    QVector<QStringList> rows;
    QStringList currentRow;
    QString currentField;
    bool inQuotes = false;

    const int n = int(csvText.size());
    for (int i = 0; i < n; ++i) {
        const QChar ch = csvText.at(i);
        if (inQuotes) {
            if (ch == QLatin1Char('"')) {
                if (i + 1 < n && csvText.at(i + 1) == QLatin1Char('"')) {
                    currentField.append(QLatin1Char('"'));
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                currentField.append(ch);
            }
        } else {
            if (ch == QLatin1Char('"')) {
                inQuotes = true;
            } else if (ch == QLatin1Char(',')) {
                currentRow.append(currentField);
                currentField.clear();
            } else if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
                if (ch == QLatin1Char('\r') && i + 1 < n && csvText.at(i + 1) == QLatin1Char('\n'))
                    ++i;
                currentRow.append(currentField);
                currentField.clear();
                if (!(currentRow.size() == 1 && currentRow.first().isEmpty())) {
                    rows.append(currentRow);
                    if (int(rows.size()) > maxRows + 1) {
                        result.truncated = true;
                        break;
                    }
                }
                currentRow.clear();
            } else {
                currentField.append(ch);
            }
        }
    }
    if (!currentField.isEmpty() || !currentRow.isEmpty()) {
        currentRow.append(currentField);
        if (!(currentRow.size() == 1 && currentRow.first().isEmpty()))
            rows.append(currentRow);
    }
    if (rows.isEmpty())
        return result;

    const QStringList header = rows.first();
    result.columns = header;
    result.columnTypes = QStringList();
    for (int c = 0; c < int(header.size()); ++c)
        result.columnTypes.append(QString());

    const int colCount = int(header.size());
    result.rows.reserve(std::max(0, int(rows.size()) - 1));
    for (int r = 1; r < int(rows.size()); ++r) {
        const QStringList &src = rows.at(r);
        QVector<QVariant> outRow;
        outRow.reserve(colCount);
        for (int c = 0; c < colCount; ++c) {
            const QString val = c < int(src.size()) ? src.at(c) : QString();
            if (val.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0)
                outRow.append(QVariant());
            else
                outRow.append(val);
        }
        result.rows.append(std::move(outRow));
    }
    return result;
}

bool isErProjectFile(const QString &path) {
    const QString lower = path.toLower();
    return lower.endsWith(QLatin1String(".qer")) ||
           lower.endsWith(QLatin1String(".qmodel")) ||
           lower.endsWith(QLatin1String(".json"));
}

er::Project loadProjectOrSqlite(const QString &path, QString *errorOut) {
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        if (errorOut)
            *errorOut = QStringLiteral("File not found: %1").arg(path);
        return {};
    }
    if (isErProjectFile(path)) {
        try {
            return er::open(path);
        } catch (const std::exception &e) {
            if (errorOut)
                *errorOut = QString::fromUtf8(e.what());
            return {};
        }
    }
    try {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = info.absoluteFilePath();
        profile.readOnly = true;
        auto db = connectDatabase(profile);
        er::ImportOptions opts;
        opts.schema = QStringLiteral("main");
        opts.includeViews = true;
        const Cancellation cancel = cancellation();
        auto imported = er::reverse(*db, profile, opts, cancel);
        return imported.project;
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QString quoteSqliteIdent(QString name) {
    name.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + name + QLatin1Char('"');
}

QString schemaDiffToSql(const QVector<er::StructureDifference> &diffs) {
    if (diffs.isEmpty())
        return QStringLiteral("-- No schema drift detected.\n");
    QStringList lines;
    lines << QStringLiteral("-- Schema drift summary (%1 differences)").arg(int(diffs.size()));
    for (int i = 0; i < int(diffs.size()); ++i) {
        const er::StructureDifference &d = diffs.at(i);
        lines << QStringLiteral("-- [%1] %2: left=%3 | right=%4")
                     .arg(d.object, d.property, d.modelValue, d.databaseValue);
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString schemaDiffToMarkdown(const QString &leftPath, const QString &rightPath,
                             const QVector<er::StructureDifference> &diffs) {
    QStringList lines;
    lines << QStringLiteral("# Schema Diff Report");
    lines << QString();
    lines << QStringLiteral("- Left: `%1`").arg(leftPath);
    lines << QStringLiteral("- Right: `%1`").arg(rightPath);
    lines << QStringLiteral("- Differences: **%1**").arg(int(diffs.size()));
    lines << QString();
    if (diffs.isEmpty()) {
        lines << QStringLiteral("Schemas are identical.");
    } else {
        lines << QStringLiteral("| Object | Property | Left | Right |");
        lines << QStringLiteral("| --- | --- | --- | --- |");
        for (int i = 0; i < int(diffs.size()); ++i) {
            const er::StructureDifference &d = diffs.at(i);
            const auto esc = [](QString s) {
                s.replace(QLatin1Char('|'), QStringLiteral("\\|"));
                s.replace(QLatin1Char('\n'), QStringLiteral(" "));
                return s;
            };
            lines << QStringLiteral("| %1 | %2 | %3 | %4 |")
                         .arg(esc(d.object), esc(d.property), esc(d.modelValue), esc(d.databaseValue));
        }
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

int runLintCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.addOption({QStringLiteral("dialect"), QStringLiteral("SQL dialect."), QStringLiteral("name"), QStringLiteral("postgresql")});
    parser.addOption({QStringLiteral("file"), QStringLiteral("SQL file path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("path"), QStringLiteral("SQL file or directory path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: text, json, or sarif."), QStringLiteral("format"), QStringLiteral("text")});
    parser.addOption({QStringLiteral("fail-on"), QStringLiteral("Gate level: error, warning, or none."), QStringLiteral("level"), QStringLiteral("error")});
    parser.addOption({QStringLiteral("no-egglog"), QStringLiteral("Disable Egglog lattice and DAG CTE lint checks.")});
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("lint"));

    if (!parser.parse(rawArgs))
        return emitError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    bool dialectOk = false;
    const sc::Dialect dialect = parseDialectOrDefault(parser.value(QStringLiteral("dialect")), &dialectOk);
    if (!dialectOk)
        return emitError(QStringLiteral("INVALID_DIALECT"),
                         QStringLiteral("Unknown SQL dialect: %1").arg(parser.value(QStringLiteral("dialect"))), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("text") && fmt != QLatin1String("json") && fmt != QLatin1String("sarif"))
        return emitError(QStringLiteral("INVALID_FORMAT"), QStringLiteral("Choose text, json, or sarif for --format."), err);

    const QString failOn = parser.value(QStringLiteral("fail-on")).trimmed().toLower();
    if (failOn != QLatin1String("error") && failOn != QLatin1String("warning") && failOn != QLatin1String("none"))
        return emitError(QStringLiteral("INVALID_FAIL_ON"), QStringLiteral("Choose error, warning, or none for --fail-on."), err);

    const bool noEgglog = parser.isSet(QStringLiteral("no-egglog"));

    QString targetPath = parser.value(QStringLiteral("path")).trimmed();
    if (targetPath.isEmpty())
        targetPath = parser.value(QStringLiteral("file")).trimmed();

    struct LintInput {
        QString uri;
        QString sql;
    };
    QVector<LintInput> inputs;
    if (targetPath.isEmpty()) {
        QString readErr;
        const QString sql = readStdinText(&readErr);
        if (!readErr.isEmpty())
            return emitError(QStringLiteral("READ_FAILED"), readErr, err);
        inputs.push_back({QStringLiteral("<stdin>"), sql});
    } else {
        const QFileInfo info(targetPath);
        if (!info.exists())
            return emitError(QStringLiteral("NOT_FOUND"), QStringLiteral("Path does not exist: %1").arg(targetPath), err);
        if (info.isDir()) {
            QDirIterator it(info.absoluteFilePath(),
                            QStringList{QStringLiteral("*.sql"), QStringLiteral("*.SQL")},
                            QDir::Files,
                            QDirIterator::Subdirectories);
            QStringList files;
            while (it.hasNext())
                files.append(it.next());
            std::sort(files.begin(), files.end());
            for (int i = 0; i < int(files.size()); ++i) {
                QString readErr;
                const QString sql = readTextFile(files.at(i), &readErr);
                if (!readErr.isEmpty())
                    return emitError(QStringLiteral("READ_FAILED"), readErr, err);
                inputs.push_back({files.at(i), sql});
            }
        } else {
            QString readErr;
            const QString sql = readTextFile(info.absoluteFilePath(), &readErr);
            if (!readErr.isEmpty())
                return emitError(QStringLiteral("READ_FAILED"), readErr, err);
            inputs.push_back({info.absoluteFilePath(), sql});
        }
    }

    struct Finding {
        QString file;
        int line = 1;
        int column = 1;
        sc::DiagnosticSeverity severity = sc::DiagnosticSeverity::Warning;
        QString ruleId;
        QString message;
    };
    QVector<Finding> findings;
    int errorCount = 0;
    int warningCount = 0;

    for (int i = 0; i < int(inputs.size()); ++i) {
        const LintInput &inp = inputs.at(i);
        const std::string src = inp.sql.toStdString();
        auto compilation = sc::compile(dialect, src, {}, nullptr, {}, inp.uri.toStdString());

        auto recordDiag = [&](const sc::Diagnostic &d, const QString &fallbackRule) {
            const sc::SourcePosition pos = compilation->source.position(d.range.begin);
            Finding f;
            f.file = inp.uri;
            f.line = int(pos.line);
            f.column = int(pos.byteColumn);
            f.severity = d.severity;
            f.ruleId = d.ruleId.empty() ? fallbackRule : QString::fromStdString(d.ruleId);
            f.message = QString::fromStdString(d.message);
            if (f.severity == sc::DiagnosticSeverity::Error)
                ++errorCount;
            else if (f.severity == sc::DiagnosticSeverity::Warning)
                ++warningCount;
            findings.push_back(std::move(f));
        };

        for (size_t di = 0; di < compilation->diagnostics.size(); ++di)
            recordDiag(compilation->diagnostics[di], QStringLiteral("syntax-error"));

        const auto lintDiags = opt::lintSql(dialect, src, *compilation);
        for (size_t di = 0; di < lintDiags.size(); ++di)
            recordDiag(lintDiags[di], QStringLiteral("sql-lint"));

        if (!noEgglog && compilation && compilation->ok()) {
            try {
                opt::LogicalPlan plan = opt::buildLogicalPlan(compilation->model);
                if (plan.root != 0) {
                    opt::lowerAllRelExpressionsToRex(plan, 8192, false, true);
                    opt::RelEGraph egraph;
                    const opt::EClassId rootClass = egraph.addPlan(plan, plan.root, nullptr);
                    if (rootClass != opt::kInvalidEClass) {
                        opt::EgglogEngine engine(egraph, nullptr);
                        opt::EgglogLimits eggLimits;
                        eggLimits.maxIterations = 4;
                        eggLimits.maxFacts = 1024;
                        eggLimits.maxDerivedNodes = 128;
                        const opt::EgglogFixpointReport eggReport = engine.runFixpoint(rootClass, eggLimits);
                        if (eggReport.emptyClassesDetected > 0) {
                            recordDiag(
                                sc::Diagnostic{
                                    sc::DiagnosticCode::InvalidQueryShape,
                                    {0, 0},
                                    "Egglog lattice analysis detected a contradictory/empty predicate; query always returns zero rows.",
                                    {},
                                    {},
                                    sc::DiagnosticSeverity::Warning,
                                    "egglog.empty_predicate"},
                                QStringLiteral("egglog.empty_predicate"));
                        }
                        if (eggReport.redundantDistinctsEliminated > 0 ||
                            eggReport.redundantGroupByKeysDetected > 0) {
                            recordDiag(
                                sc::Diagnostic{
                                    sc::DiagnosticCode::InvalidQueryShape,
                                    {0, 0},
                                    "Egglog functional-dependency analysis detected redundant DISTINCT or GROUP BY keys.",
                                    {},
                                    {},
                                    sc::DiagnosticSeverity::Hint,
                                    "egglog.redundant_distinct_or_groupby"},
                                QStringLiteral("egglog.redundant_distinct_or_groupby"));
                        }
                    }
                }
            } catch (...) {
                // Keep lint resilient on unexpected query shapes.
            }

            try {
                const opt::DagExtractionResult dagRes =
                    opt::extractDagWithCtesForSql(
                        sc::DialectProfile{dialect, sc::SqlExtension::None}, src, nullptr);
                if (!dagRes.rewrittenWithCteSql.empty() &&
                    dagRes.rewrittenWithCteSql != src &&
                    dagRes.savingRatio >= 0.10) {
                    recordDiag(
                        sc::Diagnostic{
                            sc::DiagnosticCode::InvalidQueryShape,
                            {0, 0},
                            "Duplicate subquery detected; consider extracting a shared CTE (WITH) to avoid redundant computation.",
                            {},
                            {},
                            sc::DiagnosticSeverity::Hint,
                            "egglog.extract_shared_cte"},
                        QStringLiteral("egglog.extract_shared_cte"));
                }
            } catch (...) {
                // Keep lint resilient on unexpected query shapes.
            }
        }
    }

    const bool failedGate = (failOn == QLatin1String("error") && errorCount > 0) ||
                            (failOn == QLatin1String("warning") && (errorCount > 0 || warningCount > 0));

    if (fmt == QLatin1String("sarif")) {
        QJsonArray results;
        QJsonArray rules;
        QSet<QString> seenRules;
        for (int i = 0; i < int(findings.size()); ++i) {
            const Finding &f = findings.at(i);
            if (!seenRules.contains(f.ruleId)) {
                seenRules.insert(f.ruleId);
                rules.append(QJsonObject{
                    {QStringLiteral("id"), f.ruleId},
                    {QStringLiteral("shortDescription"), QJsonObject{{QStringLiteral("text"), f.ruleId}}}
                });
            }
            results.append(QJsonObject{
                {QStringLiteral("ruleId"), f.ruleId},
                {QStringLiteral("level"), sarifLevel(f.severity)},
                {QStringLiteral("message"), QJsonObject{{QStringLiteral("text"), f.message}}},
                {QStringLiteral("locations"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("physicalLocation"), QJsonObject{
                            {QStringLiteral("artifactLocation"), QJsonObject{
                                {QStringLiteral("uri"), f.file}
                            }},
                            {QStringLiteral("region"), QJsonObject{
                                {QStringLiteral("startLine"), f.line},
                                {QStringLiteral("startColumn"), f.column}
                            }}
                        }}
                    }
                }}
            });
        }
        const QJsonObject sarif{
            {QStringLiteral("$schema"), QStringLiteral("https://json.schemastore.org/sarif-2.1.0.json")},
            {QStringLiteral("version"), QStringLiteral("2.1.0")},
            {QStringLiteral("runs"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("tool"), QJsonObject{
                        {QStringLiteral("driver"), QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("Quesail SQL Lint")},
                            {QStringLiteral("version"), quesail::versionString()},
                            {QStringLiteral("rules"), rules}
                        }}
                    }},
                    {QStringLiteral("results"), results}
                }
            }}
        };
        writeJson(sarif, out, stdout);
    } else if (fmt == QLatin1String("json")) {
        QJsonArray arr;
        for (int i = 0; i < int(findings.size()); ++i) {
            const Finding &f = findings.at(i);
            arr.append(QJsonObject{
                {QStringLiteral("file"), f.file},
                {QStringLiteral("line"), f.line},
                {QStringLiteral("column"), f.column},
                {QStringLiteral("severity"), severityName(f.severity)},
                {QStringLiteral("ruleId"), f.ruleId},
                {QStringLiteral("message"), f.message}
            });
        }
        writeJson(QJsonObject{
            {QStringLiteral("ok"), !failedGate},
            {QStringLiteral("dialect"), QString::fromLatin1(sc::dialectName(dialect))},
            {QStringLiteral("filesChecked"), int(inputs.size())},
            {QStringLiteral("errorCount"), errorCount},
            {QStringLiteral("warningCount"), warningCount},
            {QStringLiteral("findings"), arr}
        }, out, stdout);
    } else {
        QStringList lines;
        for (int i = 0; i < int(findings.size()); ++i) {
            const Finding &f = findings.at(i);
            lines << QStringLiteral("%1:%2:%3: %4 [%5] %6")
                         .arg(f.file).arg(f.line).arg(f.column)
                         .arg(severityName(f.severity), f.ruleId, f.message);
        }
        if (lines.isEmpty())
            lines << QStringLiteral("OK (%1 file(s) checked, 0 findings)").arg(int(inputs.size()));
        else
            lines << QStringLiteral("Summary: %1 error(s), %2 warning(s) across %3 file(s)")
                         .arg(errorCount).arg(warningCount).arg(int(inputs.size()));
        writeOut((lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8(), out, stdout);
    }

    return failedGate ? 2 : 0;
}

int runProfileCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.addOption({QStringLiteral("csv"), QStringLiteral("CSV file path to profile."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("sqlite"), QStringLiteral("SQLite database path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("table"), QStringLiteral("Table name in SQLite DB."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("sql"), QStringLiteral("SQL query to run on SQLite DB."), QStringLiteral("sql")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: markdown, csv, or json."), QStringLiteral("format"), QStringLiteral("json")});
    parser.addOption({QStringLiteral("max-null-rate"), QStringLiteral("Fail if any column null rate exceeds percentage (0-100)."), QStringLiteral("pct")});
    parser.addOption({QStringLiteral("fail-on-alerts"), QStringLiteral("Fail if any column triggers a quality alert.")});
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("profile"));

    if (!parser.parse(rawArgs))
        return emitError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("markdown") && fmt != QLatin1String("csv") && fmt != QLatin1String("json"))
        return emitError(QStringLiteral("INVALID_FORMAT"), QStringLiteral("Choose markdown, csv, or json for --format."), err);

    bool hasMaxNull = false;
    double maxNullPct = 100.0;
    if (parser.isSet(QStringLiteral("max-null-rate"))) {
        maxNullPct = parser.value(QStringLiteral("max-null-rate")).toDouble(&hasMaxNull);
        if (!hasMaxNull || maxNullPct < 0.0 || maxNullPct > 100.0)
            return emitError(QStringLiteral("INVALID_MAX_NULL_RATE"), QStringLiteral("Use a percentage between 0 and 100."), err);
    }

    QueryResult result;
    const QString csvPath = parser.value(QStringLiteral("csv")).trimmed();
    const QString sqlitePath = parser.value(QStringLiteral("sqlite")).trimmed();
    if (!csvPath.isEmpty()) {
        QString readErr;
        const QString csvText = readTextFile(csvPath, &readErr);
        if (!readErr.isEmpty())
            return emitError(QStringLiteral("READ_FAILED"), readErr, err);
        result = parseCsvToQueryResult(csvText, QFileInfo(csvPath).fileName());
    } else if (!sqlitePath.isEmpty()) {
        QString query = parser.value(QStringLiteral("sql")).trimmed();
        const QString table = parser.value(QStringLiteral("table")).trimmed();
        if (query.isEmpty() && !table.isEmpty())
            query = QStringLiteral("SELECT * FROM ") + quoteSqliteIdent(table);
        if (query.isEmpty())
            return emitError(QStringLiteral("MISSING_QUERY"), QStringLiteral("Provide --table or --sql with --sqlite."), err);
        try {
            ConnectionProfile profile;
            profile.driver = DatabaseKind::SQLite;
            profile.database = QFileInfo(sqlitePath).absoluteFilePath();
            profile.readOnly = true;
            auto db = connectDatabase(profile);
            QueryLimits limits;
            limits.maxRows = 100000;
            result = db->execute(query, limits, cancellation());
            if (!result.error.isEmpty())
                return emitError(QStringLiteral("QUERY_FAILED"), result.error, err);
            result.title = table.isEmpty() ? QFileInfo(sqlitePath).fileName() : table;
        } catch (const std::exception &e) {
            return emitError(QStringLiteral("SQLITE_FAILED"), QString::fromUtf8(e.what()), err);
        }
    } else {
        return emitError(QStringLiteral("MISSING_INPUT"), QStringLiteral("Specify --csv or --sqlite."), err);
    }

    const DatasetProfileReport report = computeDatasetProfile(result);
    bool gateFailed = false;
    if (parser.isSet(QStringLiteral("fail-on-alerts")) && report.alertColumnCount > 0)
        gateFailed = true;
    if (hasMaxNull) {
        for (int i = 0; i < int(report.columns.size()); ++i) {
            if (report.columns.at(i).nullRatePercent > maxNullPct) {
                gateFailed = true;
                break;
            }
        }
    }

    QByteArray output;
    if (fmt == QLatin1String("markdown"))
        output = exportDatasetProfileMarkdown(report).toUtf8();
    else if (fmt == QLatin1String("csv"))
        output = exportDatasetProfileCsv(report).toUtf8();
    else
        output = exportDatasetProfileJson(report).toUtf8();
    if (!output.endsWith('\n'))
        output.append('\n');
    writeOut(output, out, stdout);
    return gateFailed ? 2 : 0;
}

int runSchemaDiffCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.addOption({QStringLiteral("left"), QStringLiteral("Left .qer/.qmodel or SQLite file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("right"), QStringLiteral("Right .qer/.qmodel or SQLite file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: markdown, json, or sql."), QStringLiteral("format"), QStringLiteral("markdown")});
    parser.addOption({QStringLiteral("fail-on-drift"), QStringLiteral("Exit with code 2 when drift is detected.")});
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("schema-diff"));

    if (!parser.parse(rawArgs))
        return emitError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    const QString leftPath = parser.value(QStringLiteral("left")).trimmed();
    const QString rightPath = parser.value(QStringLiteral("right")).trimmed();
    if (leftPath.isEmpty() || rightPath.isEmpty())
        return emitError(QStringLiteral("MISSING_INPUT"), QStringLiteral("Specify both --left and --right."), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("markdown") && fmt != QLatin1String("json") && fmt != QLatin1String("sql"))
        return emitError(QStringLiteral("INVALID_FORMAT"), QStringLiteral("Choose markdown, json, or sql for --format."), err);

    QString leftErr, rightErr;
    const er::Project left = loadProjectOrSqlite(leftPath, &leftErr);
    if (!leftErr.isEmpty())
        return emitError(QStringLiteral("LEFT_LOAD_FAILED"), leftErr, err);
    const er::Project right = loadProjectOrSqlite(rightPath, &rightErr);
    if (!rightErr.isEmpty())
        return emitError(QStringLiteral("RIGHT_LOAD_FAILED"), rightErr, err);

    const QVector<er::StructureDifference> diffs = er::compare(left, right);
    const bool hasDrift = !diffs.isEmpty();

    if (fmt == QLatin1String("json")) {
        QJsonArray arr;
        for (int i = 0; i < int(diffs.size()); ++i) {
            const er::StructureDifference &d = diffs.at(i);
            arr.append(QJsonObject{
                {QStringLiteral("object"), d.object},
                {QStringLiteral("property"), d.property},
                {QStringLiteral("left"), d.modelValue},
                {QStringLiteral("right"), d.databaseValue}
            });
        }
        writeJson(QJsonObject{
            {QStringLiteral("identical"), !hasDrift},
            {QStringLiteral("differenceCount"), int(diffs.size())},
            {QStringLiteral("left"), leftPath},
            {QStringLiteral("right"), rightPath},
            {QStringLiteral("differences"), arr}
        }, out, stdout);
    } else if (fmt == QLatin1String("sql")) {
        writeOut(schemaDiffToSql(diffs).toUtf8(), out, stdout);
    } else {
        writeOut(schemaDiffToMarkdown(leftPath, rightPath, diffs).toUtf8(), out, stdout);
    }

    return (parser.isSet(QStringLiteral("fail-on-drift")) && hasDrift) ? 2 : 0;
}

int runMigrationPreflightCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.addOption({QStringLiteral("source-dialect"), QStringLiteral("Source SQL dialect."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("target-dialect"), QStringLiteral("Target SQL dialect."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("file"), QStringLiteral("SQL file path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("sql"), QStringLiteral("Inline SQL text."), QStringLiteral("sql")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: json or markdown."), QStringLiteral("format"), QStringLiteral("json")});
    parser.addOption({QStringLiteral("fail-on-blockers"), QStringLiteral("Exit with code 2 when blockers are found.")});
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("migration-preflight"));

    if (!parser.parse(rawArgs))
        return emitError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    bool srcOk = false;
    bool dstOk = false;
    const sc::Dialect source = parseDialectOrDefault(parser.value(QStringLiteral("source-dialect")), &srcOk);
    const sc::Dialect target = parseDialectOrDefault(parser.value(QStringLiteral("target-dialect")), &dstOk);
    if (!srcOk || !dstOk || parser.value(QStringLiteral("source-dialect")).trimmed().isEmpty() ||
        parser.value(QStringLiteral("target-dialect")).trimmed().isEmpty()) {
        return emitError(QStringLiteral("INVALID_DIALECT"), QStringLiteral("Provide valid --source-dialect and --target-dialect."), err);
    }

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("json") && fmt != QLatin1String("markdown"))
        return emitError(QStringLiteral("INVALID_FORMAT"), QStringLiteral("Choose json or markdown for --format."), err);

    QString sql = parser.value(QStringLiteral("sql"));
    const QString filePath = parser.value(QStringLiteral("file")).trimmed();
    if (sql.isEmpty() && !filePath.isEmpty()) {
        QString readErr;
        sql = readTextFile(filePath, &readErr);
        if (!readErr.isEmpty())
            return emitError(QStringLiteral("READ_FAILED"), readErr, err);
    } else if (sql.isEmpty()) {
        QString readErr;
        sql = readStdinText(&readErr);
        if (!readErr.isEmpty())
            return emitError(QStringLiteral("READ_FAILED"), readErr, err);
    }

    sc::ConversionOptions opts;
    opts.mode = sc::ConversionMode::BestEffortAnnotated;
    const sc::ConversionResult conv = sc::convertSql(source, target, sql.toStdString(), opts);

    int blockers = 0;
    int warnings = 0;
    QJsonArray diagJson;
    for (size_t i = 0; i < conv.diagnostics.size(); ++i) {
        const sc::Diagnostic &d = conv.diagnostics[i];
        const bool isBlocker = (d.severity == sc::DiagnosticSeverity::Error);
        if (isBlocker)
            ++blockers;
        else
            ++warnings;
        diagJson.append(QJsonObject{
            {QStringLiteral("severity"), severityName(d.severity)},
            {QStringLiteral("message"), QString::fromStdString(d.message)}
        });
    }
    blockers += int(conv.manualStatements);
    warnings += int(conv.degradedStatements);

    const double totalStmts = double(std::max<size_t>(1, conv.equivalentStatements + conv.degradedStatements + conv.manualStatements));
    double score = 100.0;
    if (conv.manualStatements > 0 || conv.equivalentStatements + conv.degradedStatements > 0) {
        const double weighted = double(conv.equivalentStatements) * 1.0 + double(conv.degradedStatements) * 0.6;
        score = std::clamp((weighted / totalStmts) * 100.0, 0.0, 100.0);
    } else if (blockers > 0) {
        score = 0.0;
    }

    if (fmt == QLatin1String("markdown")) {
        QStringList lines;
        lines << QStringLiteral("# Migration Preflight Report");
        lines << QString();
        lines << QStringLiteral("- Source: `%1`").arg(QString::fromLatin1(sc::dialectName(source)));
        lines << QStringLiteral("- Target: `%1`").arg(QString::fromLatin1(sc::dialectName(target)));
        lines << QStringLiteral("- Compatibility Score: **%1%**").arg(QString::number(score, 'f', 1));
        lines << QStringLiteral("- Blockers: **%1** | Warnings: **%2**").arg(blockers).arg(warnings);
        if (!conv.diagnostics.empty()) {
            lines << QString();
            lines << QStringLiteral("## Diagnostics");
            for (size_t i = 0; i < conv.diagnostics.size(); ++i) {
                lines << QStringLiteral("- [%1] %2")
                             .arg(severityName(conv.diagnostics[i].severity),
                                  QString::fromStdString(conv.diagnostics[i].message));
            }
        }
        if (!conv.sql.empty()) {
            lines << QString();
            lines << QStringLiteral("## Converted SQL");
            lines << QStringLiteral("```sql");
            lines << QString::fromStdString(conv.sql).trimmed();
            lines << QStringLiteral("```");
        }
        writeOut((lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8(), out, stdout);
    } else {
        writeJson(QJsonObject{
            {QStringLiteral("sourceDialect"), QString::fromLatin1(sc::dialectName(source))},
            {QStringLiteral("targetDialect"), QString::fromLatin1(sc::dialectName(target))},
            {QStringLiteral("compatibilityScore"), score},
            {QStringLiteral("targetValidated"), conv.targetValidated},
            {QStringLiteral("equivalentStatements"), int(conv.equivalentStatements)},
            {QStringLiteral("degradedStatements"), int(conv.degradedStatements)},
            {QStringLiteral("manualStatements"), int(conv.manualStatements)},
            {QStringLiteral("blockerCount"), blockers},
            {QStringLiteral("warningCount"), warnings},
            {QStringLiteral("diagnostics"), diagJson},
            {QStringLiteral("convertedSql"), QString::fromStdString(conv.sql)}
        }, out, stdout);
    }

    return (parser.isSet(QStringLiteral("fail-on-blockers")) && blockers > 0) ? 2 : 0;
}

int runImpactCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.addOption({QStringLiteral("table"), QStringLiteral("Target table name."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("column"), QStringLiteral("Target column name."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("schema"), QStringLiteral("Optional schema name."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("change"), QStringLiteral("Change kind: rename, drop, or narrow."), QStringLiteral("kind"), QStringLiteral("drop")});
    parser.addOption({QStringLiteral("new-column"), QStringLiteral("Proposed new column name for rename."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("path"), QStringLiteral("Repository directory to scan."), QStringLiteral("dir")});
    parser.addOption({QStringLiteral("dialect"), QStringLiteral("Default SQL dialect."), QStringLiteral("name"), QStringLiteral("postgresql")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: text, json, or markdown."), QStringLiteral("format"), QStringLiteral("text")});
    parser.addOption({QStringLiteral("cache"), QStringLiteral("Optional lineage snapshot cache file."), QStringLiteral("file")});
    parser.addOption({QStringLiteral("apply"), QStringLiteral("Apply safe cross-file rename edits to disk.")});
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("impact"));

    if (!parser.parse(rawArgs))
        return emitError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    const QString table = parser.value(QStringLiteral("table")).trimmed();
    const QString column = parser.value(QStringLiteral("column")).trimmed();
    const QString schema = parser.value(QStringLiteral("schema")).trimmed();
    const QString newCol = parser.value(QStringLiteral("new-column")).trimmed();
    const QString rootPath = parser.value(QStringLiteral("path")).trimmed();
    const QString cachePath = parser.value(QStringLiteral("cache")).trimmed();
    const bool applyEdits = parser.isSet(QStringLiteral("apply"));

    if (table.isEmpty() || column.isEmpty() || rootPath.isEmpty())
        return emitError(QStringLiteral("MISSING_INPUT"), QStringLiteral("Provide --table, --column, and --path."), err);

    const QFileInfo dirInfo(rootPath);
    if (!dirInfo.exists() || !dirInfo.isDir())
        return emitError(QStringLiteral("NOT_FOUND"), QStringLiteral("Directory does not exist: %1").arg(rootPath), err);

    const auto changeOpt = sc::parseColumnSchemaChangeKind(parser.value(QStringLiteral("change")).trimmed().toStdString());
    if (!changeOpt.has_value())
        return emitError(QStringLiteral("INVALID_CHANGE"), QStringLiteral("Choose rename, drop, or narrow for --change."), err);
    const sc::ColumnSchemaChangeKind changeKind = *changeOpt;

    if (changeKind == sc::ColumnSchemaChangeKind::Rename && newCol.isEmpty())
        return emitError(QStringLiteral("MISSING_NEW_COLUMN"), QStringLiteral("Provide --new-column when --change rename is used."), err);

    bool dialectOk = false;
    const sc::Dialect dialect = parseDialectOrDefault(parser.value(QStringLiteral("dialect")), &dialectOk);
    if (!dialectOk)
        return emitError(QStringLiteral("INVALID_DIALECT"),
                         QStringLiteral("Unknown SQL dialect: %1").arg(parser.value(QStringLiteral("dialect"))), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("text") && fmt != QLatin1String("json") && fmt != QLatin1String("markdown"))
        return emitError(QStringLiteral("INVALID_FORMAT"), QStringLiteral("Choose text, json, or markdown for --format."), err);

    sc::PersistentLineageIndex index;
    if (!cachePath.isEmpty() && QFileInfo::exists(cachePath))
        index.loadSnapshot(cachePath.toStdString());

    const sc::LineageScanStats stats = index.scanDirectoryIncremental(
        dirInfo.absoluteFilePath().toStdString(), dialect);

    if (!cachePath.isEmpty()) {
        const QString parentDir = QFileInfo(cachePath).absolutePath();
        if (!parentDir.isEmpty()) {
            QDir dir;
            dir.mkpath(parentDir);
        }
        index.saveSnapshot(cachePath.toStdString());
    }

    const sc::ColumnImpactGraphReport report = index.analyzeColumnImpact(
        schema.toStdString(), table.toStdString(), column.toStdString(), changeKind, newCol.toStdString());

    bool applied = false;
    QStringList modifiedFiles;
    QString applyError;
    bool blockedConflict = false;
    if (applyEdits) {
        if (changeKind != sc::ColumnSchemaChangeKind::Rename) {
            return emitError(QStringLiteral("APPLY_NOT_SUPPORTED"),
                             QStringLiteral("--apply is only supported with --change rename."), err);
        }
        if (report.renamePlan.hasConflicts()) {
            blockedConflict = true;
            applyError = QStringLiteral("Rename plan has unresolved conflicts.");
        } else if (report.renamePlan.ok) {
            std::vector<std::string> modVec;
            std::string errStr;
            applied = sc::PersistentLineageIndex::applyCrossFileRenamePlan(
                report.renamePlan, false, &modVec, &errStr);
            for (const auto &m : modVec)
                modifiedFiles.append(QString::fromStdString(m));
            if (!applied)
                applyError = QString::fromStdString(errStr);
        }
    }

    if (fmt == QLatin1String("json")) {
        QJsonArray pathArr;
        for (const auto &p : report.impactPaths) {
            QJsonArray chainArr;
            for (const auto &n : p.chain)
                chainArr.append(QString::fromStdString(n.format()));
            pathArr.append(QJsonObject{
                {QStringLiteral("uri"), QString::fromStdString(p.uri)},
                {QStringLiteral("sourceKind"), QString::fromLatin1(sc::lineageSourceKindName(p.sourceKind))},
                {QStringLiteral("chain"), chainArr},
                {QStringLiteral("snippet"), QString::fromStdString(p.snippet)},
                {QStringLiteral("beginOffset"), qint64(p.range.begin)},
                {QStringLiteral("endOffset"), qint64(p.range.end)}
            });
        }
        QJsonArray uriArr;
        for (const auto &u : report.affectedUris)
            uriArr.append(QString::fromStdString(u));
        QJsonArray editArr;
        for (const auto &fe : report.renamePlan.fileEdits) {
            QJsonArray teArr;
            for (const auto &te : fe.edits) {
                teArr.append(QJsonObject{
                    {QStringLiteral("begin"), qint64(te.range.begin)},
                    {QStringLiteral("end"), qint64(te.range.end)},
                    {QStringLiteral("replacement"), QString::fromStdString(te.replacement)}
                });
            }
            editArr.append(QJsonObject{
                {QStringLiteral("uri"), QString::fromStdString(fe.uri)},
                {QStringLiteral("edits"), teArr}
            });
        }
        QJsonArray conflictArr;
        for (const auto &c : report.renamePlan.conflicts)
            conflictArr.append(QString::fromStdString(c));
        QJsonArray modArr;
        for (int i = 0; i < int(modifiedFiles.size()); ++i)
            modArr.append(modifiedFiles.at(i));

        writeJson(QJsonObject{
            {QStringLiteral("ok"), !blockedConflict && (!applyEdits || applied || !report.renamePlan.ok)},
            {QStringLiteral("target"), QString::fromStdString(report.target.format())},
            {QStringLiteral("change"), QString::fromLatin1(sc::columnSchemaChangeKindName(report.changeKind))},
            {QStringLiteral("proposedNewName"), QString::fromStdString(report.proposedNewName)},
            {QStringLiteral("scan"), QJsonObject{
                {QStringLiteral("scannedFiles"), int(stats.scannedFiles)},
                {QStringLiteral("updatedFiles"), int(stats.updatedFiles)},
                {QStringLiteral("skippedUnchanged"), int(stats.skippedUnchanged)},
                {QStringLiteral("xmlFragmentsExtracted"), int(stats.xmlFragmentsExtracted)},
                {QStringLiteral("totalEdges"), int(stats.totalEdges)}
            }},
            {QStringLiteral("counts"), QJsonObject{
                {QStringLiteral("views"), int(report.viewCount)},
                {QStringLiteral("materializedViews"), int(report.materializedViewCount)},
                {QStringLiteral("routines"), int(report.routineCount)},
                {QStringLiteral("triggers"), int(report.triggerCount)},
                {QStringLiteral("events"), int(report.eventCount)},
                {QStringLiteral("repoSqlFiles"), int(report.repoSqlFileCount)},
                {QStringLiteral("mapperXmlFiles"), int(report.mapperXmlFileCount)},
                {QStringLiteral("migrationFiles"), int(report.migrationFileCount)},
                {QStringLiteral("queryTabs"), int(report.queryTabCount)}
            }},
            {QStringLiteral("affectedUris"), uriArr},
            {QStringLiteral("impactPaths"), pathArr},
            {QStringLiteral("renameEdits"), editArr},
            {QStringLiteral("conflicts"), conflictArr},
            {QStringLiteral("totalReplacements"), int(report.renamePlan.totalReplacements)},
            {QStringLiteral("applied"), applied},
            {QStringLiteral("modifiedFiles"), modArr},
            {QStringLiteral("applyError"), applyError}
        }, out, stdout);
    } else if (fmt == QLatin1String("markdown")) {
        QStringList lines;
        lines << QStringLiteral("# Column Impact Report: `%1`").arg(QString::fromStdString(report.target.format()));
        lines << QString();
        lines << QStringLiteral("- Change: `%1`").arg(QString::fromLatin1(sc::columnSchemaChangeKindName(report.changeKind)));
        if (!newCol.isEmpty())
            lines << QStringLiteral("- New Column: `%1`").arg(newCol);
        lines << QStringLiteral("- Views: **%1** | Materialized Views: **%2** | Routines: **%3** | Triggers: **%4** | Events: **%5**")
                     .arg(int(report.viewCount)).arg(int(report.materializedViewCount))
                     .arg(int(report.routineCount)).arg(int(report.triggerCount)).arg(int(report.eventCount));
        lines << QStringLiteral("- SQL Files: **%1** | MyBatis XML: **%2** | Migrations: **%3**")
                     .arg(int(report.repoSqlFileCount)).arg(int(report.mapperXmlFileCount)).arg(int(report.migrationFileCount));
        lines << QStringLiteral("- Rename Replacements: **%1** | Conflicts: **%2**")
                     .arg(int(report.renamePlan.totalReplacements)).arg(int(report.renamePlan.conflicts.size()));
        if (!report.impactPaths.empty()) {
            lines << QString();
            lines << QStringLiteral("## Impact Paths");
            for (const auto &p : report.impactPaths) {
                QStringList chainParts;
                for (const auto &n : p.chain)
                    chainParts.append(QString::fromStdString(n.format()));
                lines << QStringLiteral("- `%1` (%2)").arg(chainParts.join(QStringLiteral(" -> ")), QString::fromStdString(p.uri));
            }
        }
        writeOut((lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8(), out, stdout);
    } else {
        QStringList lines;
        lines << QStringLiteral("Impact for %1 (%2)")
                     .arg(QString::fromStdString(report.target.format()),
                          QString::fromLatin1(sc::columnSchemaChangeKindName(report.changeKind)));
        lines << QStringLiteral("Views: %1, Materialized Views: %2, Routines: %3, Triggers: %4, Events: %5, SQL: %6, XML: %7, Migrations: %8")
                     .arg(int(report.viewCount)).arg(int(report.materializedViewCount))
                     .arg(int(report.routineCount)).arg(int(report.triggerCount))
                     .arg(int(report.eventCount)).arg(int(report.repoSqlFileCount))
                     .arg(int(report.mapperXmlFileCount)).arg(int(report.migrationFileCount));
        for (const auto &p : report.impactPaths) {
            QStringList chainParts;
            for (const auto &n : p.chain)
                chainParts.append(QString::fromStdString(n.format()));
            lines << QStringLiteral("  %1 [%2]").arg(chainParts.join(QStringLiteral(" -> ")), QString::fromStdString(p.uri));
        }
        if (applyEdits) {
            lines << (applied
                ? QStringLiteral("Applied rename to %1 file(s).").arg(int(modifiedFiles.size()))
                : QStringLiteral("Rename apply skipped or failed: %1").arg(applyError));
        }
        writeOut((lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8(), out, stdout);
    }

    if (blockedConflict)
        return 2;
    if (applyEdits && report.renamePlan.ok && !applied)
        return 1;
    return 0;
}

} // namespace

bool isCiCommand(const QString &command) {
    return command == QLatin1String("lint") ||
           command == QLatin1String("profile") ||
           command == QLatin1String("schema-diff") ||
           command == QLatin1String("migration-preflight") ||
           command == QLatin1String("impact") ||
           isGovernanceCliCommand(command);
}

int runCiCommand(const QString &command,
                 const QStringList &rawArgs,
                 QByteArray *stdoutOut,
                 QByteArray *stderrOut) {
    if (isGovernanceCliCommand(command))
        return runGovernanceCliCommand(command, rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("lint"))
        return runLintCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("profile"))
        return runProfileCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("schema-diff"))
        return runSchemaDiffCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("migration-preflight"))
        return runMigrationPreflightCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("impact"))
        return runImpactCommand(rawArgs, stdoutOut, stderrOut);
    return emitError(QStringLiteral("INVALID_COMMAND"), QStringLiteral("Unknown CI command: %1").arg(command), stderrOut);
}

} // namespace quesail::cli
