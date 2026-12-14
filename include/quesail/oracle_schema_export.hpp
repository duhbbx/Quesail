#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace quesail {
void writeOracleSchemaSql(Database&, const QString& owner, QIODevice&, const TaskContext&, bool withData);
qint64 writeOracleTableInsertSql(Database&, const QString& owner, const QString& table, const TaskContext&,
                                const std::function<void(const QByteArray&)>& write);
QString exportOracleSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&, bool withData = false);
QStringList buildOracleExpdpArguments(const QString& schema,
                                      const QString& directoryObject,
                                      const QString& dumpFile,
                                      const QString& logFile = {},
                                      int parallel = 1,
                                      bool compressAll = true,
                                      const QString& flashbackTime = {});

struct OracleDdlDisplayOptions {
    bool includeStorage = true;
    bool includeTablespace = true;
    bool includeSegmentAttributes = true;
    bool includeSchemaPrefix = true;
};
QString formatOracleDdlForDisplay(const QString& rawDdl,
                                  const OracleDdlDisplayOptions& options = {});
QString oracleViewSourceFallbackSql(const QString& owner, const QString& viewName);
QString oracleDbmsOutputEnableSql(int bufferBytes = 1000000);
QString oracleDbmsOutputFetchSql(int maxLines = 200);
QString oracleSequencesCatalogSql(const QString& owner, bool fallbackToUserSequences = true);
QString oracleSafeSelectColumnExpr(const QString& quotedColumn,
                                   const QString& columnType,
                                   int maxPreviewChars = 4000);
QString oracleObjectGrantsCatalogSql(const QString& owner, const QString& objectName);
QString buildOracleObjectGrantDdl(const QString& owner,
                                  const QString& objectName,
                                  const QString& grantee,
                                  const QString& privilege,
                                  bool grantable = false,
                                  bool includeSchemaPrefix = true);
}
