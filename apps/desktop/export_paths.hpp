#pragma once

#include <QDateTime>
#include <QFileDialog>
#include <QString>

namespace quesail {
struct ConnectionProfile;
struct QueryResult;
struct TableDefinition;
enum class DatabaseKind;

namespace ui {
struct ExportContext {
  QString connection, database, schema;
  bool iotdbTable = false;
  QStringList columnComments;
};

ExportContext exportContext(const ConnectionProfile &, QString database = {}, QString schema = {});
QString systemDownloadDirectory();
bool isAccessibleDirectory(const QString &directoryPath, bool forWrite = false);
QString resolveDownloadDirectory(const QString &configuredDir,
                                 const QString &systemDownloadDir,
                                 bool forWrite = false,
                                 const QString &homeDir = {});
void setExportDirectory(QWidget &, const QString &customDirectory);
QString resolveDefaultFileDirectory(const QWidget *, bool forWrite = false);
QString exportDirectory(const QWidget *);
QString defaultOpenDirectory(const QWidget *, const QString &preferredPath = {});
void configureOpenFileDialog(QFileDialog &, const QWidget *parent,
                             const QString &initialPath = {},
                             const QString &filters = {},
                             bool showHidden = false);
QString chooseOpenFile(QWidget *parent, const QString &title,
                       const QString &initialPath = {},
                       const QString &filters = {},
                       bool showHidden = false);
QString defaultSaveFilePath(const QWidget *, const QString &defaultFileName,
                            const QString &preferredPath = {});
QString exportStem(const ExportContext &, const QString &purpose,
                   const QDateTime &time = QDateTime::currentDateTime());
QString chooseExportFile(QWidget *, const QString &title, const ExportContext &,
                         const QString &purpose, const QString &filters,
                         QString *selectedFilter = nullptr, QFileDialog::Options = {});
QString loadLastResultExportFilter(const QString &availableFilters);
void saveLastResultExportFilter(const QString &selectedFilter);
QString exportCachedResult(QWidget *, const QueryResult &, const ExportContext &,
                           const QString &purpose, DatabaseKind, QString tableName,
                           const TableDefinition *tableDefinition = nullptr);
QString resolvePersistentBackupDirectory(const QString &configuredDir,
                                         const QString &lastUsedDir,
                                         const QString &fallbackDir);
} // namespace ui
} // namespace quesail
