// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/repo_lineage_coordinator.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/git_workspace.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <optional>
#include <string>
#include <vector>

namespace quesail {
namespace {

namespace sc = sql::compiler;

sc::Dialect resolveDialect(DatabaseKind kind) {
    if (const auto d = compilerDialectFor(kind))
        return *d;
    return sc::Dialect::PostgreSQL;
}

std::optional<sc::LineageSourceKind> classifyMetadataObjectKind(const QString &rawKind) {
    const QString low = rawKind.trimmed().toLower();
    if (low == QLatin1String("view"))
        return sc::LineageSourceKind::DatabaseView;
    if (low == QLatin1String("materializedview") ||
        low == QLatin1String("materialized view") ||
        low == QLatin1String("materialized_view") ||
        low == QLatin1String("matview")) {
        return sc::LineageSourceKind::MaterializedView;
    }
    if (low == QLatin1String("procedure") ||
        low == QLatin1String("function") ||
        low == QLatin1String("routine") ||
        low == QLatin1String("package") ||
        low == QLatin1String("package body") ||
        low == QLatin1String("packagebody")) {
        return sc::LineageSourceKind::DatabaseRoutine;
    }
    if (low == QLatin1String("trigger"))
        return sc::LineageSourceKind::DatabaseTrigger;
    if (low == QLatin1String("event"))
        return sc::LineageSourceKind::DatabaseEvent;
    return std::nullopt;
}

QString buildMetadataObjectUri(const MetadataSnapshot &meta, const MetadataObject &obj) {
    const QString kindLower = obj.kind.trimmed().toLower();
    const QString dbName = obj.database.isEmpty() ? meta.database : obj.database;
    const QString schemaName = obj.schema.isEmpty() ? meta.schema : obj.schema;
    return QStringLiteral("db://%1/%2/%3/%4/%5")
        .arg(meta.profileId, dbName, schemaName, kindLower, obj.name);
}

} // namespace

QString RepoLineageCoordinator::defaultCachePath(const QString &cacheDir, const QString &scopeKey) {
    if (cacheDir.trimmed().isEmpty())
        return {};
    const QByteArray digest = QCryptographicHash::hash(
        scopeKey.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QDir(cacheDir).filePath(
        QStringLiteral("lineage_%1.qlin").arg(QString::fromLatin1(digest)));
}

void RepoLineageCoordinator::loadCacheIfPresent(const QString &cachePath) {
    cachePath_ = cachePath.trimmed();
    if (cachePath_.isEmpty())
        return;
    const QFileInfo info(cachePath_);
    if (!info.exists() || !info.isFile())
        return;
    index_.loadSnapshot(cachePath_.toStdString());
}

void RepoLineageCoordinator::saveCacheIfConfigured() const {
    if (cachePath_.isEmpty())
        return;
    const QFileInfo info(cachePath_);
    const QString parentDir = info.absolutePath();
    if (!parentDir.isEmpty()) {
        QDir dir;
        dir.mkpath(parentDir);
    }
    index_.saveSnapshot(cachePath_.toStdString());
}

sc::LineageScanStats RepoLineageCoordinator::indexMetadataSnapshot(
    const MetadataSnapshotPtr &snapshot,
    DatabaseKind kind) {
    sc::LineageScanStats stats;
    if (!snapshot)
        return stats;

    const sc::Dialect dialect = resolveDialect(kind != DatabaseKind::Unknown ? kind : snapshot->driver);
    const int objCount = int(snapshot->objects.size());
    for (int i = 0; i < objCount; ++i) {
        const MetadataObject &obj = snapshot->objects.at(i);
        if (obj.definition.trimmed().isEmpty())
            continue;
        const auto sourceKindOpt = classifyMetadataObjectKind(obj.kind);
        if (!sourceKindOpt.has_value())
            continue;
        ++stats.scannedFiles;
        const QString uri = buildMetadataObjectUri(*snapshot, obj);
        const QByteArray utf8 = obj.definition.toUtf8();
        const std::string_view defView(utf8.constData(), std::size_t(utf8.size()));
        const bool updated = index_.upsertDocument(
            uri.toStdString(), *sourceKindOpt, dialect, defView, snapshot->refreshedMs * 1000000LL);
        if (updated)
            ++stats.updatedFiles;
        else
            ++stats.skippedUnchanged;
    }
    stats.totalEdges = index_.edgeCount();
    return stats;
}

sc::LineageScanStats RepoLineageCoordinator::indexGitRepository(
    const QString &directoryOrRepoRoot,
    DatabaseKind kind,
    const sc::WorkspaceScanOptions &options) {
    sc::LineageScanStats stats;
    const QString trimmed = directoryOrRepoRoot.trimmed();
    if (trimmed.isEmpty())
        return stats;

    const QFileInfo info(trimmed);
    if (!info.exists() || !info.isDir())
        return stats;

    QString effectiveRoot = info.absoluteFilePath();
    const GitWorkspaceSummary summary = inspectGitWorkspace(effectiveRoot);
    if (summary.isGitRepo && !summary.repoRoot.isEmpty())
        effectiveRoot = summary.repoRoot;
    repoRoot_ = effectiveRoot;

    const sc::Dialect dialect = resolveDialect(kind);
    return index_.scanDirectoryIncremental(effectiveRoot.toStdString(), dialect, options);
}

sc::ColumnImpactGraphReport RepoLineageCoordinator::analyzeColumnChange(
    const QString &schema,
    const QString &table,
    const QString &column,
    sc::ColumnSchemaChangeKind changeKind,
    const QString &proposedNewName) const {
    return index_.analyzeColumnImpact(
        schema.toStdString(),
        table.toStdString(),
        column.toStdString(),
        changeKind,
        proposedNewName.toStdString());
}

bool RepoLineageCoordinator::applyCrossFileRename(
    const sc::WorkspaceRenamePlan &plan,
    bool dryRun,
    QStringList *modifiedFilesOut,
    QString *errorOut) const {
    std::vector<std::string> modified;
    std::string err;
    const bool ok = sc::PersistentLineageIndex::applyCrossFileRenamePlan(
        plan, dryRun, modifiedFilesOut ? &modified : nullptr, errorOut ? &err : nullptr);
    if (modifiedFilesOut) {
        modifiedFilesOut->clear();
        for (const auto &p : modified)
            modifiedFilesOut->append(QString::fromStdString(p));
    }
    if (errorOut && !ok)
        *errorOut = QString::fromStdString(err);
    return ok;
}

} // namespace quesail
