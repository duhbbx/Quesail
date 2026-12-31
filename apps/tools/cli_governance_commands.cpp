// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cli_governance_commands.hpp"

#include "quesail/agent_access.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/er_model.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/quesail_engine.hpp"
#include "quesail/referential_subset.hpp"
#include "quesail/storage_waste_advisor.hpp"

#include <QCommandLineParser>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <cstdio>

namespace quesail::cli {
namespace {

void writeBytes(const QByteArray &bytes, QByteArray *capture, FILE *stream) {
    if (capture) {
        capture->append(bytes);
        return;
    }
    if (!bytes.isEmpty()) {
        std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
        std::fflush(stream);
    }
}

void writeJsonObj(const QJsonObject &obj, QByteArray *capture, FILE *stream) {
    QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (!bytes.endsWith('\n'))
        bytes.append('\n');
    writeBytes(bytes, capture, stream);
}

int emitCliError(const QString &code, const QString &message, QByteArray *errOut) {
    writeJsonObj(QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QJsonObject{
            {QStringLiteral("code"), code},
            {QStringLiteral("message"), message}
        }}
    }, errOut, stderr);
    return 1;
}

bool writeFileAtomic(const QString &path, const QByteArray &bytes, QString *errorOut) {
    const QFileInfo info(path);
    const QString dirPath = info.absolutePath();
    if (!dirPath.isEmpty() && !QDir().mkpath(dirPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to create output directory: %1").arg(dirPath);
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    return true;
}

bool parseBoundedInt(const QCommandLineParser &parser,
                     const QString &option,
                     int defaultValue,
                     int minValue,
                     int maxValue,
                     int &outValue,
                     QString *errorOut) {
    if (!parser.isSet(option)) {
        outValue = defaultValue;
        return true;
    }
    bool ok = false;
    const int val = parser.value(option).toInt(&ok);
    if (!ok || val < minValue || val > maxValue) {
        if (errorOut)
            *errorOut = QStringLiteral("--%1 must be an integer between %2 and %3.")
                            .arg(option).arg(minValue).arg(maxValue);
        return false;
    }
    outValue = val;
    return true;
}

bool resolveSourceProfile(const QCommandLineParser &parser,
                          bool readOnlySource,
                          ConnectionProfile &outProfile,
                          QString *workspacePathOut,
                          QString *errorOut) {
    const QString sqlitePath = parser.value(QStringLiteral("sqlite")).trimmed();
    const QString connRef = parser.value(QStringLiteral("connection")).trimmed();
    if (!sqlitePath.isEmpty() && !connRef.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Specify either --sqlite or --connection, not both.");
        return false;
    }
    if (sqlitePath.isEmpty() && connRef.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Specify --sqlite <path> or --connection <id-or-name>.");
        return false;
    }

    const QString dataDir = parser.isSet(QStringLiteral("data-dir"))
        ? QDir(parser.value(QStringLiteral("data-dir"))).absolutePath()
        : defaultWorkspaceDirectory();
    const QString workspace = localStorePath(dataDir);
    if (workspacePathOut)
        *workspacePathOut = workspace;

    if (!sqlitePath.isEmpty()) {
        const QFileInfo info(sqlitePath);
        if (!info.exists() || !info.isFile()) {
            if (errorOut)
                *errorOut = QStringLiteral("SQLite file not found: %1").arg(sqlitePath);
            return false;
        }
        outProfile = ConnectionProfile{};
        outProfile.name = info.fileName();
        outProfile.driver = DatabaseKind::SQLite;
        outProfile.database = info.absoluteFilePath();
        outProfile.credentialSource = CredentialSource::Passwordless;
        outProfile.readOnly = readOnlySource;
        return true;
    }

    try {
        const auto profiles = ProfileStore(workspace).loadWorkspace().connections;
        auto it = std::find_if(profiles.cbegin(), profiles.cend(), [&connRef](const ConnectionProfile &p) {
            return p.id == connRef || p.name == connRef;
        });
        if (it == profiles.cend()) {
            if (errorOut)
                *errorOut = QStringLiteral("Saved connection not found: %1").arg(connRef);
            return false;
        }
        outProfile = *it;
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return false;
    }

    if (parser.isSet(QStringLiteral("database"))) {
        const QString dbOverride = parser.value(QStringLiteral("database")).trimmed();
        if (!dbOverride.isEmpty())
            outProfile.database = dbOverride;
    }
    if (readOnlySource)
        outProfile.readOnly = true;
    if (outProfile.credentialSource != CredentialSource::Passwordless &&
        (outProfile.credentialSource != CredentialSource::LocalEncrypted || !outProfile.savePassword)) {
        if (errorOut)
            *errorOut = QStringLiteral("Connection '%1' does not have saved credentials or passwordless mode enabled.").arg(outProfile.name);
        return false;
    }
    return true;
}

bool isProtectedWorkspacePath(const QString &candidatePath, const QString &workspace) {
    if (candidatePath.trimmed().isEmpty() || workspace.trimmed().isEmpty())
        return false;
    const QFileInfo cand(candidatePath);
    const QFileInfo ws(workspace);
    const QString candAbs = cand.exists() ? cand.canonicalFilePath() : QDir::cleanPath(cand.absoluteFilePath());
    const QString wsAbs = ws.exists() ? ws.canonicalFilePath() : QDir::cleanPath(ws.absoluteFilePath());
    if (!candAbs.isEmpty() && candAbs == wsAbs)
        return true;
    const QString prevName = previousProductName().toLower() + QStringLiteral(".sqlite");
    const QString wsDir = ws.exists() ? ws.canonicalPath() : ws.absolutePath();
    const QString candDir = cand.exists() ? cand.canonicalPath() : cand.absolutePath();
    return !wsDir.isEmpty() && candDir == wsDir && cand.fileName().compare(prevName, Qt::CaseInsensitive) == 0;
}

int piiRiskRank(ComplianceRiskLevel risk) {
    switch (risk) {
    case ComplianceRiskLevel::Low: return 1;
    case ComplianceRiskLevel::Medium: return 2;
    case ComplianceRiskLevel::High: return 3;
    case ComplianceRiskLevel::Critical: return 4;
    }
    return 0;
}

int parsePiiFailOn(const QString &raw, bool *ok) {
    const QString v = raw.trimmed().toLower();
    if (v.isEmpty() || v == QLatin1String("none")) { *ok = true; return 0; }
    if (v == QLatin1String("low")) { *ok = true; return 1; }
    if (v == QLatin1String("medium")) { *ok = true; return 2; }
    if (v == QLatin1String("high")) { *ok = true; return 3; }
    if (v == QLatin1String("critical")) { *ok = true; return 4; }
    *ok = false;
    return 0;
}

int storageSeverityRank(StorageWasteSeverity sev) {
    switch (sev) {
    case StorageWasteSeverity::Info: return 1;
    case StorageWasteSeverity::Warn: return 2;
    case StorageWasteSeverity::High: return 3;
    }
    return 0;
}

int parseStorageFailOn(const QString &raw, bool *ok) {
    const QString v = raw.trimmed().toLower();
    if (v.isEmpty() || v == QLatin1String("none")) { *ok = true; return 0; }
    if (v == QLatin1String("info")) { *ok = true; return 1; }
    if (v == QLatin1String("warn") || v == QLatin1String("warning")) { *ok = true; return 2; }
    if (v == QLatin1String("high")) { *ok = true; return 3; }
    *ok = false;
    return 0;
}

void addCommonSourceOptions(QCommandLineParser &parser) {
    parser.addOption({QStringLiteral("sqlite"), QStringLiteral("Path to a SQLite database file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("connection"), QStringLiteral("Saved Quesail connection ID or name."), QStringLiteral("id")});
    parser.addOption({QStringLiteral("data-dir"), QStringLiteral("Quesail workspace directory."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("database"), QStringLiteral("Override target database name."), QStringLiteral("name")});
}

QJsonObject storageReportToJson(const StorageWasteReport &report) {
    QJsonArray findingsArr;
    for (int i = 0; i < int(report.findings.size()); ++i) {
        const auto &f = report.findings.at(i);
        findingsArr.append(QJsonObject{
            {QStringLiteral("category"), storageWasteCategoryKey(f.category)},
            {QStringLiteral("categoryLabel"), storageWasteCategoryLabel(f.category)},
            {QStringLiteral("severity"), storageWasteSeverityKey(f.severity)},
            {QStringLiteral("severityLabel"), storageWasteSeverityLabel(f.severity)},
            {QStringLiteral("schema"), f.schema},
            {QStringLiteral("table"), f.table},
            {QStringLiteral("objectName"), f.objectName},
            {QStringLiteral("estimatedReclaimBytes"), qint64(f.estimatedReclaimBytes)},
            {QStringLiteral("estimatedReclaimFormatted"), formatStorageBytes(f.estimatedReclaimBytes)},
            {QStringLiteral("metricSummary"), f.metricSummary},
            {QStringLiteral("detail"), f.detail},
            {QStringLiteral("remediationSql"), f.remediationSql},
            {QStringLiteral("lowLockNote"), f.lowLockNote}
        });
    }
    QJsonArray warningsArr;
    for (int i = 0; i < int(report.warnings.size()); ++i)
        warningsArr.append(report.warnings.at(i));
    return QJsonObject{
        {QStringLiteral("ok"), report.error.isEmpty() && !report.cancelled},
        {QStringLiteral("engineName"), report.engineName},
        {QStringLiteral("connectionLabel"), report.connectionLabel},
        {QStringLiteral("generatedAtIso"), report.generatedAtIso},
        {QStringLiteral("totalReclaimableBytes"), qint64(report.totalReclaimableBytes)},
        {QStringLiteral("totalReclaimableFormatted"), formatStorageBytes(report.totalReclaimableBytes)},
        {QStringLiteral("counts"), QJsonObject{
            {QStringLiteral("unusedIndexes"), report.unusedIndexCount},
            {QStringLiteral("redundantIndexes"), report.redundantIndexCount},
            {QStringLiteral("bloat"), report.bloatCount},
            {QStringLiteral("oversizedColumns"), report.oversizedColumnCount},
            {QStringLiteral("coldPartitions"), report.coldPartitionCount}
        }},
        {QStringLiteral("findings"), findingsArr},
        {QStringLiteral("warnings"), warningsArr},
        {QStringLiteral("error"), report.error},
        {QStringLiteral("cancelled"), report.cancelled}
    };
}

int runPiiScanCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Scan a database for residual sensitive data (read-only, redacted output)."));
    parser.addHelpOption();
    addCommonSourceOptions(parser);
    parser.addOption({QStringLiteral("schema"), QStringLiteral("Schema filter."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("sample-rows"), QStringLiteral("Rows sampled per table (1..5000)."), QStringLiteral("count"), QStringLiteral("100")});
    parser.addOption({QStringLiteral("max-tables"), QStringLiteral("Maximum tables to scan (1..2000)."), QStringLiteral("count"), QStringLiteral("200")});
    parser.addOption({QStringLiteral("no-pii"), QStringLiteral("Disable PII detectors.")});
    parser.addOption({QStringLiteral("no-secrets"), QStringLiteral("Disable secret/credential detectors.")});
    parser.addOption({QStringLiteral("custom-regex"), QStringLiteral("Optional custom regex pattern."), QStringLiteral("pattern")});
    parser.addOption({QStringLiteral("custom-label"), QStringLiteral("Label for custom regex rule."), QStringLiteral("label")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: json, markdown, or sql."), QStringLiteral("fmt"), QStringLiteral("json")});
    parser.addOption({QStringLiteral("out"), QStringLiteral("Write formatted output to this file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("sql-out"), QStringLiteral("Write batch in-place masking SQL to this file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("fail-on"), QStringLiteral("Exit 2 on finding at or above: none, low, medium, high, critical."), QStringLiteral("level"), QStringLiteral("none")});

    QStringList args = rawArgs;
    if (args.size() >= 2 && args.at(1) == QLatin1String("pii-scan"))
        args.removeAt(1);
    if (!parser.parse(args))
        return emitCliError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    ConnectionProfile profile;
    QString workspace;
    QString resolveErr;
    if (!resolveSourceProfile(parser, true, profile, &workspace, &resolveErr))
        return emitCliError(QStringLiteral("SOURCE_ERROR"), resolveErr, err);

    ComplianceScanOptions opts;
    QString numErr;
    if (!parseBoundedInt(parser, QStringLiteral("sample-rows"), 100, 1, 5000, opts.sampleRowsPerTable, &numErr) ||
        !parseBoundedInt(parser, QStringLiteral("max-tables"), 200, 1, 2000, opts.maxTables, &numErr))
        return emitCliError(QStringLiteral("INVALID_ARGS"), numErr, err);
    opts.scanPii = !parser.isSet(QStringLiteral("no-pii"));
    opts.scanSecrets = !parser.isSet(QStringLiteral("no-secrets"));
    opts.customRegex = parser.value(QStringLiteral("custom-regex"));
    opts.customRuleLabel = parser.value(QStringLiteral("custom-label"));

    bool failOnOk = false;
    const int failRank = parsePiiFailOn(parser.value(QStringLiteral("fail-on")), &failOnOk);
    if (!failOnOk)
        return emitCliError(QStringLiteral("INVALID_ARGS"), QStringLiteral("Invalid --fail-on value for pii-scan."), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("json") && fmt != QLatin1String("markdown") && fmt != QLatin1String("sql"))
        return emitCliError(QStringLiteral("INVALID_ARGS"), QStringLiteral("Use json, markdown, or sql for --format."), err);

    ComplianceScanReport report;
    try {
        auto db = connectDatabase(profile);
        if (!db)
            return emitCliError(QStringLiteral("CONNECT_FAILED"), QStringLiteral("Could not connect to database."), err);
        report = runPiiComplianceScan(*db, profile, parser.value(QStringLiteral("schema")).trimmed(), opts, cancellation());
    } catch (const std::exception &e) {
        return emitCliError(QStringLiteral("SCAN_FAILED"), QString::fromUtf8(e.what()), err);
    }

    if (!report.error.isEmpty())
        return emitCliError(QStringLiteral("SCAN_FAILED"), report.error, err);

    const QString batchSql = buildBatchInPlaceMaskingSql(profile.driver, report.findings);
    const QString sqlOutPath = parser.value(QStringLiteral("sql-out")).trimmed();
    if (!sqlOutPath.isEmpty()) {
        QString saveErr;
        if (!writeFileAtomic(sqlOutPath, batchSql.toUtf8(), &saveErr))
            return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
    }

    QByteArray rendered;
    if (fmt == QLatin1String("markdown")) {
        rendered = renderComplianceReportMarkdown(report).toUtf8();
    } else if (fmt == QLatin1String("sql")) {
        rendered = batchSql.toUtf8();
    } else {
        rendered = renderComplianceReportJson(report).toUtf8();
    }
    if (!rendered.endsWith('\n'))
        rendered.append('\n');

    const QString outPath = parser.value(QStringLiteral("out")).trimmed();
    if (!outPath.isEmpty()) {
        QString saveErr;
        if (!writeFileAtomic(outPath, rendered, &saveErr))
            return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
    }
    writeBytes(rendered, out, stdout);

    if (failRank > 0) {
        for (int i = 0; i < int(report.findings.size()); ++i) {
            if (piiRiskRank(report.findings.at(i).risk) >= failRank)
                return 2;
        }
    }
    return 0;
}

int runStorageAuditCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Audit database storage, indexes, bloat, and oversized columns (read-only)."));
    parser.addHelpOption();
    addCommonSourceOptions(parser);
    parser.addOption({QStringLiteral("schema"), QStringLiteral("Schema filter."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("max-tables"), QStringLiteral("Maximum tables to sample (1..500)."), QStringLiteral("count"), QStringLiteral("40")});
    parser.addOption({QStringLiteral("sample-rows"), QStringLiteral("Sample rows per table (1..50000)."), QStringLiteral("count"), QStringLiteral("2000")});
    parser.addOption({QStringLiteral("cold-days"), QStringLiteral("Cold partition age threshold in days (1..3650)."), QStringLiteral("days"), QStringLiteral("180")});
    parser.addOption({QStringLiteral("skip-unused-indexes"), QStringLiteral("Skip unused index checks.")});
    parser.addOption({QStringLiteral("skip-redundant-indexes"), QStringLiteral("Skip redundant index checks.")});
    parser.addOption({QStringLiteral("skip-bloat"), QStringLiteral("Skip table bloat/fragmentation checks.")});
    parser.addOption({QStringLiteral("skip-oversized"), QStringLiteral("Skip oversized column checks.")});
    parser.addOption({QStringLiteral("skip-cold-partitions"), QStringLiteral("Skip cold partition checks.")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: json, markdown, or sql."), QStringLiteral("fmt"), QStringLiteral("json")});
    parser.addOption({QStringLiteral("out"), QStringLiteral("Write formatted output to this file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("sql-out"), QStringLiteral("Write review-only remediation SQL to this file."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("fail-on"), QStringLiteral("Exit 2 on finding at or above: none, info, warn, high."), QStringLiteral("level"), QStringLiteral("none")});

    QStringList args = rawArgs;
    if (args.size() >= 2 && args.at(1) == QLatin1String("storage-audit"))
        args.removeAt(1);
    if (!parser.parse(args))
        return emitCliError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    ConnectionProfile profile;
    QString workspace;
    QString resolveErr;
    if (!resolveSourceProfile(parser, true, profile, &workspace, &resolveErr))
        return emitCliError(QStringLiteral("SOURCE_ERROR"), resolveErr, err);

    StorageWasteScanOptions opts;
    QString numErr;
    if (!parseBoundedInt(parser, QStringLiteral("max-tables"), 40, 1, 500, opts.maxTablesToSample, &numErr) ||
        !parseBoundedInt(parser, QStringLiteral("sample-rows"), 2000, 1, 50000, opts.sampleRowsPerTable, &numErr) ||
        !parseBoundedInt(parser, QStringLiteral("cold-days"), 180, 1, 3650, opts.coldPartitionDays, &numErr))
        return emitCliError(QStringLiteral("INVALID_ARGS"), numErr, err);
    opts.checkUnusedIndexes = !parser.isSet(QStringLiteral("skip-unused-indexes"));
    opts.checkRedundantIndexes = !parser.isSet(QStringLiteral("skip-redundant-indexes"));
    opts.checkTableBloat = !parser.isSet(QStringLiteral("skip-bloat"));
    opts.checkOversizedColumns = !parser.isSet(QStringLiteral("skip-oversized"));
    opts.checkColdPartitions = !parser.isSet(QStringLiteral("skip-cold-partitions"));

    bool failOnOk = false;
    const int failRank = parseStorageFailOn(parser.value(QStringLiteral("fail-on")), &failOnOk);
    if (!failOnOk)
        return emitCliError(QStringLiteral("INVALID_ARGS"), QStringLiteral("Invalid --fail-on value for storage-audit."), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("json") && fmt != QLatin1String("markdown") && fmt != QLatin1String("sql"))
        return emitCliError(QStringLiteral("INVALID_ARGS"), QStringLiteral("Use json, markdown, or sql for --format."), err);

    StorageWasteReport report;
    try {
        auto db = connectDatabase(profile);
        if (!db)
            return emitCliError(QStringLiteral("CONNECT_FAILED"), QStringLiteral("Could not connect to database."), err);
        report = runStorageWasteAnalysis(*db, profile, parser.value(QStringLiteral("schema")).trimmed(), opts, cancellation());
    } catch (const std::exception &e) {
        return emitCliError(QStringLiteral("AUDIT_FAILED"), QString::fromUtf8(e.what()), err);
    }

    if (!report.error.isEmpty())
        return emitCliError(QStringLiteral("AUDIT_FAILED"), report.error, err);

    const QString sqlScript = renderStorageWasteSql(report);
    const QString sqlOutPath = parser.value(QStringLiteral("sql-out")).trimmed();
    if (!sqlOutPath.isEmpty()) {
        QString saveErr;
        if (!writeFileAtomic(sqlOutPath, sqlScript.toUtf8(), &saveErr))
            return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
    }

    QByteArray rendered;
    if (fmt == QLatin1String("markdown")) {
        rendered = renderStorageWasteMarkdown(report).toUtf8();
    } else if (fmt == QLatin1String("sql")) {
        rendered = sqlScript.toUtf8();
    } else {
        rendered = QJsonDocument(storageReportToJson(report)).toJson(QJsonDocument::Indented);
    }
    if (!rendered.endsWith('\n'))
        rendered.append('\n');

    const QString outPath = parser.value(QStringLiteral("out")).trimmed();
    if (!outPath.isEmpty()) {
        QString saveErr;
        if (!writeFileAtomic(outPath, rendered, &saveErr))
            return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
    }
    writeBytes(rendered, out, stdout);

    if (failRank > 0) {
        for (int i = 0; i < int(report.findings.size()); ++i) {
            if (storageSeverityRank(report.findings.at(i).severity) >= failRank)
                return 2;
        }
    }
    return 0;
}

QJsonObject subsetPlanToJson(const SubsetPlan &plan) {
    QJsonArray entriesArr;
    for (int i = 0; i < int(plan.orderedEntries.size()); ++i) {
        const auto &e = plan.orderedEntries.at(i);
        entriesArr.append(QJsonObject{
            {QStringLiteral("schema"), e.schema},
            {QStringLiteral("table"), e.table},
            {QStringLiteral("direction"), subsetDirectionLabel(e.direction)},
            {QStringLiteral("hopDepth"), e.hopDepth},
            {QStringLiteral("estimatedOrder"), e.estimatedOrder},
            {QStringLiteral("parentRefs"), QJsonArray::fromStringList(e.parentRefs)},
            {QStringLiteral("childRefs"), QJsonArray::fromStringList(e.childRefs)},
            {QStringLiteral("enabled"), e.enabled}
        });
    }
    QJsonArray masksArr;
    for (int i = 0; i < int(plan.autoDetectedMasks.size()); ++i) {
        const auto &m = plan.autoDetectedMasks.at(i);
        masksArr.append(QJsonObject{
            {QStringLiteral("schema"), m.schema},
            {QStringLiteral("table"), m.table},
            {QStringLiteral("column"), m.column},
            {QStringLiteral("strategy"), subsetMaskStrategyKey(m.strategy)}
        });
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("mode"), QStringLiteral("plan")},
        {QStringLiteral("orderedTables"), entriesArr},
        {QStringLiteral("cyclicTables"), QJsonArray::fromStringList(plan.cyclicTables)},
        {QStringLiteral("autoDetectedMasks"), masksArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(plan.warnings)}
    };
}

QString subsetPlanToMarkdown(const SubsetPlan &plan) {
    QStringList lines;
    lines << QStringLiteral("# Referential Subset Extraction Plan");
    lines << QString();
    lines << QStringLiteral("| Order | Table | Direction | Hop | Parents | Children |");
    lines << QStringLiteral("| ---: | --- | --- | ---: | --- | --- |");
    for (int i = 0; i < int(plan.orderedEntries.size()); ++i) {
        const auto &e = plan.orderedEntries.at(i);
        const QString qname = e.schema.isEmpty() ? e.table : (e.schema + QLatin1Char('.') + e.table);
        lines << QStringLiteral("| %1 | `%2` | %3 | %4 | %5 | %6 |")
                     .arg(e.estimatedOrder)
                     .arg(qname, subsetDirectionLabel(e.direction))
                     .arg(e.hopDepth)
                     .arg(e.parentRefs.join(QStringLiteral(", ")),
                          e.childRefs.join(QStringLiteral(", ")));
    }
    if (!plan.autoDetectedMasks.isEmpty()) {
        lines << QString();
        lines << QStringLiteral("## Auto-Detected Mask Rules");
        for (int i = 0; i < int(plan.autoDetectedMasks.size()); ++i) {
            const auto &m = plan.autoDetectedMasks.at(i);
            lines << QStringLiteral("- `%1.%2.%3` -> `%4`")
                         .arg(m.schema, m.table, m.column, subsetMaskStrategyKey(m.strategy));
        }
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QJsonObject subsetReportToJson(const SubsetExecutionReport &report) {
    QJsonArray statsArr;
    for (int i = 0; i < int(report.tableStats.size()); ++i) {
        const auto &s = report.tableStats.at(i);
        statsArr.append(QJsonObject{
            {QStringLiteral("schema"), s.schema},
            {QStringLiteral("table"), s.table},
            {QStringLiteral("direction"), subsetDirectionLabel(s.direction)},
            {QStringLiteral("extractedRows"), qint64(s.extractedRows)},
            {QStringLiteral("maskedCells"), qint64(s.maskedCells)}
        });
    }
    return QJsonObject{
        {QStringLiteral("ok"), report.error.isEmpty() && !report.cancelled && report.fkCheckPassed},
        {QStringLiteral("mode"), QStringLiteral("extract")},
        {QStringLiteral("totalRowsExtracted"), qint64(report.totalRowsExtracted)},
        {QStringLiteral("maskedCells"), qint64(report.maskedCells)},
        {QStringLiteral("fkCheckPassed"), report.fkCheckPassed},
        {QStringLiteral("fkViolations"), QJsonArray::fromStringList(report.fkViolations)},
        {QStringLiteral("elapsedMs"), qint64(report.elapsedMs)},
        {QStringLiteral("tableStats"), statsArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(report.warnings)},
        {QStringLiteral("error"), report.error},
        {QStringLiteral("cancelled"), report.cancelled}
    };
}

QString subsetReportToMarkdown(const SubsetExecutionReport &report) {
    QStringList lines;
    lines << QStringLiteral("# Referential Subset Extraction Report");
    lines << QString();
    lines << QStringLiteral("- Total rows extracted: **%1**").arg(report.totalRowsExtracted);
    lines << QStringLiteral("- Masked cells: **%1**").arg(report.maskedCells);
    lines << QStringLiteral("- FK check passed: **%1**").arg(report.fkCheckPassed ? QStringLiteral("yes") : QStringLiteral("no"));
    lines << QStringLiteral("- Elapsed: **%1 ms**").arg(report.elapsedMs);
    lines << QString();
    lines << QStringLiteral("| Table | Direction | Rows | Masked Cells |");
    lines << QStringLiteral("| --- | --- | ---: | ---: |");
    for (int i = 0; i < int(report.tableStats.size()); ++i) {
        const auto &s = report.tableStats.at(i);
        const QString qname = s.schema.isEmpty() ? s.table : (s.schema + QLatin1Char('.') + s.table);
        lines << QStringLiteral("| `%1` | %2 | %3 | %4 |")
                     .arg(qname, subsetDirectionLabel(s.direction))
                     .arg(s.extractedRows)
                     .arg(s.maskedCells);
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

int runSubsetExtractCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Plan or extract a referentially intact, deterministically masked subset."));
    parser.addHelpOption();
    addCommonSourceOptions(parser);
    parser.addOption({QStringLiteral("seed-table"), QStringLiteral("Seed table name (required)."), QStringLiteral("table")});
    parser.addOption({QStringLiteral("seed-schema"), QStringLiteral("Seed schema name (defaults to 'main' for SQLite)."), QStringLiteral("schema")});
    parser.addOption({QStringLiteral("seed-where"), QStringLiteral("Optional SQL WHERE predicate for seed table."), QStringLiteral("expr")});
    parser.addOption({QStringLiteral("max-seed-rows"), QStringLiteral("Maximum seed rows (1..50000)."), QStringLiteral("count"), QStringLiteral("1000")});
    parser.addOption({QStringLiteral("max-rows-per-table"), QStringLiteral("Maximum rows per table (1..100000)."), QStringLiteral("count"), QStringLiteral("5000")});
    parser.addOption({QStringLiteral("max-depth"), QStringLiteral("Maximum FK traversal depth (0..16)."), QStringLiteral("depth"), QStringLiteral("4")});
    parser.addOption({QStringLiteral("no-parents"), QStringLiteral("Do not pull parent FK rows.")});
    parser.addOption({QStringLiteral("no-children"), QStringLiteral("Do not pull child FK rows.")});
    parser.addOption({QStringLiteral("salt"), QStringLiteral("Deterministic masking salt."), QStringLiteral("text")});
    parser.addOption({QStringLiteral("no-auto-mask"), QStringLiteral("Disable auto-detected PII masking rules.")});
    parser.addOption({QStringLiteral("plan-only"), QStringLiteral("Compute and print extraction plan without extracting rows.")});
    parser.addOption({QStringLiteral("target-sqlite"), QStringLiteral("Output SQLite file path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("export-sql"), QStringLiteral("Output SQL script file path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("format"), QStringLiteral("Output format: json or markdown."), QStringLiteral("fmt"), QStringLiteral("json")});
    parser.addOption({QStringLiteral("out"), QStringLiteral("Write formatted report to this file."), QStringLiteral("path")});

    QStringList args = rawArgs;
    if (args.size() >= 2 && args.at(1) == QLatin1String("subset-extract"))
        args.removeAt(1);
    if (!parser.parse(args))
        return emitCliError(QStringLiteral("INVALID_ARGS"), parser.errorText(), err);

    const QString seedTable = parser.value(QStringLiteral("seed-table")).trimmed();
    if (seedTable.isEmpty())
        return emitCliError(QStringLiteral("INVALID_ARGS"), QStringLiteral("--seed-table is required."), err);

    const QString fmt = parser.value(QStringLiteral("format")).trimmed().toLower();
    if (fmt != QLatin1String("json") && fmt != QLatin1String("markdown"))
        return emitCliError(QStringLiteral("INVALID_ARGS"), QStringLiteral("Use json or markdown for --format."), err);

    ConnectionProfile profile;
    QString workspace;
    QString resolveErr;
    if (!resolveSourceProfile(parser, true, profile, &workspace, &resolveErr))
        return emitCliError(QStringLiteral("SOURCE_ERROR"), resolveErr, err);

    if (!er::supportsReverse(profile.driver))
        return emitCliError(QStringLiteral("UNSUPPORTED_DRIVER"), QStringLiteral("This driver does not support reverse-engineering table schemas."), err);

    SubsetExtractionConfig cfg;
    cfg.seedTable = seedTable;
    cfg.seedSchema = parser.value(QStringLiteral("seed-schema")).trimmed();
    if (cfg.seedSchema.isEmpty() && profile.driver == DatabaseKind::SQLite)
        cfg.seedSchema = QStringLiteral("main");
    cfg.seedWhere = parser.value(QStringLiteral("seed-where")).trimmed();
    cfg.pullParents = !parser.isSet(QStringLiteral("no-parents"));
    cfg.pullChildren = !parser.isSet(QStringLiteral("no-children"));
    cfg.deterministicSalt = parser.value(QStringLiteral("salt"));
    cfg.targetSqlitePath = parser.value(QStringLiteral("target-sqlite")).trimmed();
    cfg.exportSqlPath = parser.value(QStringLiteral("export-sql")).trimmed();

    QString numErr;
    if (!parseBoundedInt(parser, QStringLiteral("max-seed-rows"), 1000, 1, 50000, cfg.maxSeedRows, &numErr) ||
        !parseBoundedInt(parser, QStringLiteral("max-rows-per-table"), 5000, 1, 100000, cfg.maxRowsPerTable, &numErr) ||
        !parseBoundedInt(parser, QStringLiteral("max-depth"), 4, 0, 16, cfg.maxDepth, &numErr))
        return emitCliError(QStringLiteral("INVALID_ARGS"), numErr, err);

    if (!cfg.targetSqlitePath.isEmpty() && isProtectedWorkspacePath(cfg.targetSqlitePath, workspace))
        return emitCliError(QStringLiteral("PROTECTED_TARGET"), QStringLiteral("Refusing to write subset output over the Quesail workspace database."), err);

    const bool planOnly = parser.isSet(QStringLiteral("plan-only"));
    try {
        auto db = connectDatabase(profile);
        if (!db)
            return emitCliError(QStringLiteral("CONNECT_FAILED"), QStringLiteral("Could not connect to source database."), err);
        er::ImportOptions importOpts;
        importOpts.schema = cfg.seedSchema;
        importOpts.includeViews = false;
        const auto reversed = er::reverse(*db, profile, importOpts, cancellation());
        QVector<TableDefinition> tables;
        tables.reserve(int(reversed.project.entities.size()));
        for (int i = 0; i < int(reversed.project.entities.size()); ++i) {
            if (!reversed.project.entities.at(i).removed)
                tables.append(reversed.project.entities.at(i).table);
        }
        if (!parser.isSet(QStringLiteral("no-auto-mask")))
            cfg.maskRules = detectDefaultSubsetMaskRules(tables);

        if (planOnly) {
            const SubsetPlan plan = planReferentialSubset(tables, cfg);
            QByteArray rendered = fmt == QLatin1String("markdown")
                ? subsetPlanToMarkdown(plan).toUtf8()
                : QJsonDocument(subsetPlanToJson(plan)).toJson(QJsonDocument::Indented);
            if (!rendered.endsWith('\n'))
                rendered.append('\n');
            const QString outPath = parser.value(QStringLiteral("out")).trimmed();
            if (!outPath.isEmpty()) {
                QString saveErr;
                if (!writeFileAtomic(outPath, rendered, &saveErr))
                    return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
            }
            writeBytes(rendered, out, stdout);
            return 0;
        }

        const SubsetExecutionReport report = runReferentialSubset(*db, profile, tables, cfg, cancellation());
        if (!report.error.isEmpty())
            return emitCliError(QStringLiteral("EXTRACT_FAILED"), report.error, err);
        QByteArray rendered = fmt == QLatin1String("markdown")
            ? subsetReportToMarkdown(report).toUtf8()
            : QJsonDocument(subsetReportToJson(report)).toJson(QJsonDocument::Indented);
        if (!rendered.endsWith('\n'))
            rendered.append('\n');
        const QString outPath = parser.value(QStringLiteral("out")).trimmed();
        if (!outPath.isEmpty()) {
            QString saveErr;
            if (!writeFileAtomic(outPath, rendered, &saveErr))
                return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
        }
        writeBytes(rendered, out, stdout);
        return report.fkCheckPassed ? 0 : 2;
    } catch (const std::exception &e) {
        return emitCliError(QStringLiteral("EXTRACT_FAILED"), QString::fromUtf8(e.what()), err);
    }
}

int runSemanticGraphCommand(const QStringList &rawArgs, QByteArray *out, QByteArray *err) {
    QCommandLineParser parser;
    parser.setSingleDashWordOptionMode(QCommandLineParser::ParseAsLongOptions);
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("semantic-graph"));
    parser.addOption({QStringLiteral("sqlite"), QStringLiteral("SQLite database path."), QStringLiteral("path")});
    parser.addOption({QStringLiteral("connection"), QStringLiteral("Saved connection id or name."), QStringLiteral("ref")});
    parser.addOption({QStringLiteral("data-dir"), QStringLiteral("Quesail workspace directory."), QStringLiteral("dir")});
    parser.addOption({QStringLiteral("database"), QStringLiteral("Target database name."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("schema"), QStringLiteral("Target schema name."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("mode"), QStringLiteral("Query mode: stats, impact, summarize, or rag."), QStringLiteral("mode"), QStringLiteral("stats")});
    parser.addOption({QStringLiteral("kind"), QStringLiteral("Entity kind: table, view, materialized_view, column, routine, script."), QStringLiteral("kind"), QStringLiteral("table")});
    parser.addOption({QStringLiteral("object"), QStringLiteral("Target object name for impact/summarize."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("column"), QStringLiteral("Target column name for impact/summarize."), QStringLiteral("name")});
    parser.addOption({QStringLiteral("sql"), QStringLiteral("SQL text for rag mode."), QStringLiteral("sql")});
    parser.addOption({QStringLiteral("script-dir"), QStringLiteral("Optional directory of .sql files to index into Layer 4."), QStringLiteral("dir")});
    parser.addOption({QStringLiteral("max-depth"), QStringLiteral("Maximum traversal depth (1-6)."), QStringLiteral("n"), QStringLiteral("3")});
    parser.addOption({QStringLiteral("max-nodes"), QStringLiteral("Maximum returned nodes (1-256)."), QStringLiteral("n"), QStringLiteral("128")});
    parser.addOption({QStringLiteral("out"), QStringLiteral("Optional output JSON file path."), QStringLiteral("path")});
    if (!parser.parse(rawArgs))
        return emitCliError(QStringLiteral("INVALID_OPTIONS"), parser.errorText(), err);

    int maxDepth = 3;
    int maxNodes = 128;
    QString parseErr;
    if (!parseBoundedInt(parser, QStringLiteral("max-depth"), 3, 1, 6, maxDepth, &parseErr) ||
        !parseBoundedInt(parser, QStringLiteral("max-nodes"), 128, 1, 256, maxNodes, &parseErr)) {
        return emitCliError(QStringLiteral("INVALID_OPTIONS"), parseErr, err);
    }

    const QString dataDir = parser.isSet(QStringLiteral("data-dir"))
        ? QDir(parser.value(QStringLiteral("data-dir"))).absolutePath()
        : defaultWorkspaceDirectory();
    const QString workspace = localStorePath(dataDir);
    const QJsonObject args{
        {QStringLiteral("database"), parser.value(QStringLiteral("database")).trimmed()},
        {QStringLiteral("schema"), parser.value(QStringLiteral("schema")).trimmed()},
        {QStringLiteral("mode"), parser.value(QStringLiteral("mode")).trimmed().toLower()},
        {QStringLiteral("kind"), parser.value(QStringLiteral("kind")).trimmed().toLower()},
        {QStringLiteral("object"), parser.value(QStringLiteral("object")).trimmed()},
        {QStringLiteral("column"), parser.value(QStringLiteral("column")).trimmed()},
        {QStringLiteral("sql"), parser.value(QStringLiteral("sql"))},
        {QStringLiteral("scriptDir"), parser.value(QStringLiteral("script-dir")).trimmed()},
        {QStringLiteral("maxDepth"), maxDepth},
        {QStringLiteral("maxNodes"), maxNodes},
    };
    QString code, msg;
    const QJsonObject result = querySemanticGraphFromProfile(
        workspace,
        parser.value(QStringLiteral("connection")).trimmed(),
        parser.value(QStringLiteral("sqlite")).trimmed(),
        args,
        &code,
        &msg);
    if (!code.isEmpty())
        return emitCliError(code, msg, err);

    QByteArray rendered = QJsonDocument(result).toJson(QJsonDocument::Indented);
    if (!rendered.endsWith('\n'))
        rendered.append('\n');
    const QString outPath = parser.value(QStringLiteral("out")).trimmed();
    if (!outPath.isEmpty()) {
        QString saveErr;
        if (!writeFileAtomic(outPath, rendered, &saveErr))
            return emitCliError(QStringLiteral("IO_ERROR"), saveErr, err);
    }
    writeBytes(rendered, out, stdout);
    return 0;
}

} // namespace

QJsonObject querySemanticGraphFromProfile(const QString &workspacePath,
                                          const QString &profileRef,
                                          const QString &sqlitePath,
                                          const QJsonObject &args,
                                          QString *errorCodeOut,
                                          QString *errorMsgOut) {
    auto fail = [&](const QString &code, const QString &msg) -> QJsonObject {
        if (errorCodeOut) *errorCodeOut = code;
        if (errorMsgOut) *errorMsgOut = msg;
        return {};
    };
    if (!sqlitePath.trimmed().isEmpty() && !profileRef.trimmed().isEmpty())
        return fail(QStringLiteral("INVALID_OPTIONS"), QStringLiteral("Specify either sqlite or connection, not both."));
    if (sqlitePath.trimmed().isEmpty() && profileRef.trimmed().isEmpty())
        return fail(QStringLiteral("INVALID_OPTIONS"), QStringLiteral("Specify sqlite or connection."));

    ConnectionProfile profile;
    if (!sqlitePath.trimmed().isEmpty()) {
        const QFileInfo fi(sqlitePath.trimmed());
        if (!fi.exists() || !fi.isFile())
            return fail(QStringLiteral("NOT_FOUND"), QStringLiteral("SQLite file not found: %1").arg(sqlitePath));
        profile.id = QStringLiteral("sqlite:") + fi.fileName();
        profile.name = fi.fileName();
        profile.driver = DatabaseKind::SQLite;
        profile.database = fi.absoluteFilePath();
        profile.credentialSource = CredentialSource::Passwordless;
        profile.readOnly = true;
    } else {
        try {
            const auto profiles = ProfileStore(workspacePath).loadWorkspace().connections;
            auto it = std::find_if(profiles.cbegin(), profiles.cend(), [&profileRef](const ConnectionProfile &p) {
                return p.id == profileRef || p.name == profileRef;
            });
            if (it == profiles.cend())
                return fail(QStringLiteral("NOT_FOUND"), QStringLiteral("Saved connection not found: %1").arg(profileRef));
            profile = *it;
        } catch (const std::exception &e) {
            return fail(QStringLiteral("CONNECTION_FAILED"), QString::fromUtf8(e.what()));
        }
        profile.readOnly = true;
        if (profile.credentialSource != CredentialSource::Passwordless &&
            (profile.credentialSource != CredentialSource::LocalEncrypted || !profile.savePassword)) {
            return fail(QStringLiteral("CREDENTIALS_REQUIRED"),
                        QStringLiteral("Connection '%1' lacks saved credentials or passwordless mode.").arg(profile.name));
        }
    }

    const QString dbOverride = args.value(QStringLiteral("database")).toString().trimmed();
    if (!dbOverride.isEmpty() && sqlitePath.trimmed().isEmpty())
        profile.database = dbOverride;
    const QString schema = args.value(QStringLiteral("schema")).toString().trimmed();
    const QString mode = args.value(QStringLiteral("mode")).toString(QStringLiteral("stats")).trimmed().toLower();
    const QString kind = args.value(QStringLiteral("kind")).toString(QStringLiteral("table")).trimmed().toLower();
    const QString objectName = args.value(QStringLiteral("object")).toString().trimmed();
    const QString colName = args.value(QStringLiteral("column")).toString().trimmed();
    const QString sql = args.value(QStringLiteral("sql")).toString();
    const QString scriptDir = args.value(QStringLiteral("scriptDir")).toString().trimmed();
    const int maxDepth = std::clamp(args.value(QStringLiteral("maxDepth")).toInt(3), 1, 6);
    const int maxNodes = std::clamp(args.value(QStringLiteral("maxNodes")).toInt(128), 1, 256);

    QString effectiveDb = profile.database;
    QString effectiveSchema = schema;
    QuesailEngine engine;
    try {
        auto db = connectDatabase(profile);
        const Cancellation token = cancellation();
        MetadataSnapshot snap = collectMetadata(*db, profile, schema, token, false, false);
        if (snap.profileId.trimmed().isEmpty())
            snap.profileId = profile.id;
        effectiveDb = snap.database;
        if (effectiveSchema.isEmpty()) {
            effectiveSchema = snap.schema;
            if (effectiveSchema.isEmpty()) {
                for (int i = 0; i < int(snap.objects.size()); ++i) {
                    if (!snap.objects.at(i).schema.trimmed().isEmpty()) {
                        effectiveSchema = snap.objects.at(i).schema.trimmed();
                        break;
                    }
                }
            }
        }
        engine.ingestMetadataSnapshot(snap, true);

        if (supportsDependencyGraph(profile.driver)) {
            CatalogNode root;
            root.kind = QStringLiteral("database");
            root.database = profile.database;
            root.name = profile.database;
            CatalogDependencyResult deps = readCatalogDependencies(*db, profile, root, true, token);
            if (deps.error.isEmpty() && !deps.cancelled) {
                for (int i = 0; i < int(deps.edges.size()); ++i) {
                    auto &e = deps.edges[i];
                    if (e.dependent.database.trimmed().isEmpty() || (profile.driver == DatabaseKind::SQLite && e.dependent.database == e.dependent.schema)) e.dependent.database = effectiveDb;
                    if (e.dependent.schema.trimmed().isEmpty()) e.dependent.schema = effectiveSchema;
                    if (e.referenced.database.trimmed().isEmpty() || (profile.driver == DatabaseKind::SQLite && e.referenced.database == e.referenced.schema)) e.referenced.database = effectiveDb;
                    if (e.referenced.schema.trimmed().isEmpty()) e.referenced.schema = effectiveSchema;
                }
                engine.ingestCatalogDependencies(profile.id, profile.driver, deps);
            }
        }
    } catch (const std::exception &e) {
        return fail(QStringLiteral("QUERY_FAILED"), QString::fromUtf8(e.what()));
    }

    if (!workspacePath.trimmed().isEmpty() && QFileInfo::exists(workspacePath)) {
        const auto storedSnaps = loadLatestStorageSnapshots(workspacePath);
        for (int i = 0; i < int(storedSnaps.size()); ++i) {
            if (storedSnaps.at(i).profileId == profile.id)
                engine.attachStorageSnapshot(storedSnaps.at(i));
        }
        const auto storedReports = loadLatestComplianceReports(workspacePath);
        for (int i = 0; i < int(storedReports.size()); ++i) {
            if (storedReports.at(i).first == profile.id)
                engine.attachComplianceReport(profile.id, storedReports.at(i).second);
        }
    }

    if (!scriptDir.isEmpty()) {
        QDirIterator it(scriptDir, QStringList{QStringLiteral("*.sql")}, QDir::Files, QDirIterator::Subdirectories);
        int count = 0;
        while (it.hasNext() && count < 128) {
            const QString filePath = it.next();
            QFile f(filePath);
            if (f.size() <= 0 || f.size() > 256 * 1024 || !f.open(QIODevice::ReadOnly))
                continue;
            const QString content = QString::fromUtf8(f.read(256 * 1024));
            const QString relId = QStringLiteral("script:") + QDir(scriptDir).relativeFilePath(filePath);
            engine.ingestSqlScript(profile.id, profile.driver, effectiveDb, effectiveSchema, relId, content);
            ++count;
        }
    }

    QString rpcMethod;
    QJsonObject params;
    if (mode == QLatin1String("stats")) {
        rpcMethod = QStringLiteral("engine.graph_stats");
    } else if (mode == QLatin1String("impact")) {
        if (objectName.isEmpty())
            return fail(QStringLiteral("INVALID_OPTIONS"), QStringLiteral("object is required for mode=impact."));
        rpcMethod = QStringLiteral("engine.impact");
        params = QJsonObject{
            {QStringLiteral("profileId"), profile.id},
            {QStringLiteral("database"), effectiveDb},
            {QStringLiteral("schema"), effectiveSchema},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("name"), objectName},
            {QStringLiteral("column"), colName},
            {QStringLiteral("maxDepth"), maxDepth},
            {QStringLiteral("maxNodes"), maxNodes},
        };
    } else if (mode == QLatin1String("summarize")) {
        if (objectName.isEmpty())
            return fail(QStringLiteral("INVALID_OPTIONS"), QStringLiteral("object is required for mode=summarize."));
        rpcMethod = QStringLiteral("engine.summarize_entity");
        params = QJsonObject{
            {QStringLiteral("profileId"), profile.id},
            {QStringLiteral("database"), effectiveDb},
            {QStringLiteral("schema"), effectiveSchema},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("name"), objectName},
            {QStringLiteral("column"), colName},
        };
    } else if (mode == QLatin1String("rag")) {
        if (sql.trimmed().isEmpty())
            return fail(QStringLiteral("INVALID_OPTIONS"), QStringLiteral("sql is required for mode=rag."));
        rpcMethod = QStringLiteral("engine.rag_context");
        params = QJsonObject{
            {QStringLiteral("profileId"), profile.id},
            {QStringLiteral("driver"), databaseKindKey(profile.driver)},
            {QStringLiteral("database"), effectiveDb},
            {QStringLiteral("schema"), effectiveSchema},
            {QStringLiteral("sql"), sql},
            {QStringLiteral("maxHops"), std::min(maxDepth, 3)},
            {QStringLiteral("maxNodes"), std::min(maxNodes, 64)},
        };
    } else {
        return fail(QStringLiteral("INVALID_OPTIONS"), QStringLiteral("Unsupported mode: %1 (expected stats, impact, summarize, or rag).").arg(mode));
    }

    const QJsonObject resp = engine.dispatchJsonRpc(QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 1},
        {QStringLiteral("method"), rpcMethod},
        {QStringLiteral("params"), params},
    });
    if (resp.contains(QStringLiteral("error"))) {
        const QJsonObject errObj = resp.value(QStringLiteral("error")).toObject();
        return fail(QStringLiteral("RPC_ERROR"), errObj.value(QStringLiteral("message")).toString());
    }
    QJsonObject result = resp.value(QStringLiteral("result")).toObject();
    result.insert(QStringLiteral("mode"), mode);
    result.insert(QStringLiteral("profileId"), profile.id);
    return result;
}

bool isGovernanceCliCommand(const QString &command) {
    return command == QLatin1String("pii-scan") ||
           command == QLatin1String("storage-audit") ||
           command == QLatin1String("subset-extract") ||
           command == QLatin1String("semantic-graph");
}

int runGovernanceCliCommand(const QString &command,
                            const QStringList &rawArgs,
                            QByteArray *stdoutOut,
                            QByteArray *stderrOut) {
    if (command == QLatin1String("pii-scan"))
        return runPiiScanCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("storage-audit"))
        return runStorageAuditCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("subset-extract"))
        return runSubsetExtractCommand(rawArgs, stdoutOut, stderrOut);
    if (command == QLatin1String("semantic-graph"))
        return runSemanticGraphCommand(rawArgs, stdoutOut, stderrOut);
    return emitCliError(QStringLiteral("INVALID_COMMAND"), QStringLiteral("Unknown governance command: %1").arg(command), stderrOut);
}

} // namespace quesail::cli
