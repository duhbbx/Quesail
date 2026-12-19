#pragma once
#include "export_paths.hpp"
#include "application_settings.hpp"
#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"
#include <optional>
class QWidget;
void showSqlOptimization(QWidget *, quesail::sql::compiler::Dialect,
                         const QString &,
                         const quesail::sql::compiler::NameResolutionContext &,
                         quesail::MetadataSnapshotPtr, const QString &storePath,
                         const QString &cacheKey,
                         const ApplicationSettings &settings = {},
                         quesail::ui::ExportContext = {},
                         quesail::DatabaseKind = quesail::DatabaseKind::Unknown,
                         quesail::sql::compiler::ServerVersionOptions = {},
                         std::optional<quesail::ConnectionProfile> liveProfile = std::nullopt);
