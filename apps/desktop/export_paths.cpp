#include "quesail/analytical_jdbc.hpp"
#include "quesail/i18n.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/table_design.hpp"
#include "export_paths.hpp"
#include "quesail/iotdb.hpp"
#include "task_center.hpp"
#include "quesail/result_export.hpp"
#include "quesail/types.hpp"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QInputDialog>
#include "message_dialog.hpp"
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QVariant>
#include <QStringList>
#include <stdexcept>

namespace quesail::ui {
namespace {
constexpr auto directoryProperty = "quesailExportDirectory";

QString namePart(QString part) {
  static const QRegularExpression unsafe(R"re([<>:"/\\|?*\x{0000}-\x{001f}\x{007f}])re");
  part = part.trimmed().replace(unsafe, "_");
  while (part.startsWith('.'))
    part.remove(0, 1);
  part.truncate(48);
  while (part.toUtf8().size() > 48)
    part.chop(1);
  while (!part.isEmpty()) {
    const auto last = part.at(part.size() - 1);
    if (last != '.' && !last.isSpace() && !last.isHighSurrogate())
      break;
    part.chop(1);
  }
  return part;
}

QString suffixFor(const QString &filter) {
  static const QRegularExpression extension(R"(\*\.([a-zA-Z0-9.]+))");
  return extension.match(filter).captured(1);
}

QString filename(const QString &stem, const QString &suffix) {
  return suffix.isEmpty() ? stem : stem + '.' + suffix;
}

QString expandUserPath(QString raw) {
  raw = raw.trimmed();
  if (raw == QLatin1String("~"))
    return QDir::homePath();
  if (raw.startsWith(QStringLiteral("~/")) || raw.startsWith(QStringLiteral("~\\")))
    return QDir::home().filePath(raw.mid(2));
  return raw;
}

bool hasControlChars(const QString &value) {
  for (const QChar ch : value) {
    if (ch.unicode() < 32)
      return true;
  }
  return false;
}

QString sanitizeFileName(QString raw) {
  raw = QFileInfo(raw.trimmed()).fileName();
  const QString cleaned = namePart(raw);
  return cleaned.isEmpty() ? QStringLiteral("quesail-export") : cleaned;
}

QString configuredDirectoryProperty(const QWidget *widget) {
  for (; widget; widget = widget->parentWidget()) {
    const auto setting = widget->property(directoryProperty);
    if (setting.isValid())
      return setting.toString();
  }
  if (qApp) {
    const auto appSetting = qApp->property(directoryProperty);
    if (appSetting.isValid())
      return appSetting.toString();
  }
  return {};
}
} // namespace

ExportContext exportContext(const ConnectionProfile &profile, QString database, QString schema) {
  if (database.isEmpty())
    database = profile.database;
  if (profile.driver == DatabaseKind::SQLite) {
    if (database == "main" || database == profile.database)
      database = QFileInfo(profile.database).completeBaseName();
    if (schema == "main")
      schema.clear();
  } else if (isMySqlFamily(profile.driver) && database == schema) {
    schema.clear();
  }
  return {profile.name, database, schema, profile.iotdbTable};
}

QString systemDownloadDirectory() {
  const auto path = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
  return path.isEmpty() ? QDir::home().filePath("Downloads") : path;
}

bool isAccessibleDirectory(const QString &directoryPath, bool forWrite) {
  const QString expanded = expandUserPath(directoryPath);
  if (expanded.isEmpty() || hasControlChars(expanded))
    return false;
  const QFileInfo info(QDir::cleanPath(expanded));
  if (!info.exists() || !info.isDir() || !info.isReadable())
    return false;
#ifndef Q_OS_WIN
  if (!info.isExecutable())
    return false;
#endif
  if (forWrite && !info.isWritable())
    return false;
  return true;
}

QString resolveDownloadDirectory(const QString &configuredDir,
                                 const QString &systemDownloadDir,
                                 bool forWrite,
                                 const QString &homeDir) {
  const QString fallbackHome = homeDir.trimmed().isEmpty()
      ? QDir::homePath()
      : QDir::cleanPath(expandUserPath(homeDir));
  const QString configured = expandUserPath(configuredDir);
  if (!configured.isEmpty()) {
    if (isAccessibleDirectory(configured, forWrite))
      return QDir::cleanPath(QFileInfo(configured).absoluteFilePath());
    return fallbackHome;
  }
  const QString systemDir = expandUserPath(systemDownloadDir);
  if (isAccessibleDirectory(systemDir, forWrite))
    return QDir::cleanPath(QFileInfo(systemDir).absoluteFilePath());
  return fallbackHome;
}

void setExportDirectory(QWidget &widget, const QString &customDirectory) {
  widget.setProperty(directoryProperty, customDirectory);
  if (qApp && widget.inherits("QMainWindow"))
    qApp->setProperty(directoryProperty, customDirectory);
}

QString resolveDefaultFileDirectory(const QWidget *widget, bool forWrite) {
  return resolveDownloadDirectory(configuredDirectoryProperty(widget), systemDownloadDirectory(), forWrite);
}

QString exportDirectory(const QWidget *widget) {
  return resolveDefaultFileDirectory(widget, true);
}

QString defaultOpenDirectory(const QWidget *widget, const QString &preferredPath) {
  const QString expanded = expandUserPath(preferredPath);
  if (!expanded.isEmpty() && !hasControlChars(expanded)) {
    const QFileInfo pref(expanded);
    if (pref.isDir()) {
      if (isAccessibleDirectory(pref.absoluteFilePath(), false))
        return QDir::cleanPath(pref.absoluteFilePath());
    } else if ((pref.isFile() || pref.isAbsolute()) && isAccessibleDirectory(pref.absolutePath(), false)) {
      return QDir::cleanPath(pref.absolutePath());
    }
  }
  return resolveDefaultFileDirectory(widget, false);
}

void configureOpenFileDialog(QFileDialog &dialog, const QWidget *parent,
                             const QString &initialPath, const QString &filters,
                             bool showHidden) {
  dialog.setAcceptMode(QFileDialog::AcceptOpen);
  dialog.setFileMode(QFileDialog::ExistingFile);
  if (showHidden)
    dialog.setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
  if (!filters.isEmpty())
    dialog.setNameFilter(filters);
  const QString expanded = expandUserPath(initialPath);
  if (!expanded.isEmpty() && !hasControlChars(expanded)) {
    const QFileInfo info(expanded);
    if (info.isFile() && isAccessibleDirectory(info.absolutePath(), false)) {
      dialog.setDirectory(QDir::cleanPath(info.absolutePath()));
      dialog.selectFile(QDir::cleanPath(info.absoluteFilePath()));
      return;
    }
  }
  dialog.setDirectory(defaultOpenDirectory(parent, expanded));
}

QString chooseOpenFile(QWidget *parent, const QString &title,
                       const QString &initialPath, const QString &filters,
                       bool showHidden) {
  QFileDialog dialog(parent, title);
  configureOpenFileDialog(dialog, parent, initialPath, filters, showHidden);
  return dialog.exec() == QDialog::Accepted ? dialog.selectedFiles().value(0) : QString{};
}

QString defaultSaveFilePath(const QWidget *widget, const QString &defaultFileName,
                            const QString &preferredPath) {
  const QString sanitizedDefault = sanitizeFileName(defaultFileName);
  const QString expanded = expandUserPath(preferredPath);
  if (!expanded.isEmpty() && !hasControlChars(expanded)) {
    const QFileInfo pref(expanded);
    if (pref.isDir()) {
      if (isAccessibleDirectory(pref.absoluteFilePath(), true))
        return QDir(QDir::cleanPath(pref.absoluteFilePath())).filePath(sanitizedDefault);
    } else if (pref.isAbsolute() && isAccessibleDirectory(pref.absolutePath(), true)) {
      const QString prefName = pref.fileName().trimmed();
      return QDir(QDir::cleanPath(pref.absolutePath()))
          .filePath(prefName.isEmpty() ? sanitizedDefault : sanitizeFileName(prefName));
    }
  }
  const QString baseDir = resolveDefaultFileDirectory(widget, true);
  return QDir(baseDir).filePath(sanitizedDefault);
}

QString exportStem(const ExportContext &context, const QString &purpose, const QDateTime &time) {
  auto connection = namePart(context.connection);
  if (connection.isEmpty())
    connection = "Quesail";
  QStringList parts{connection};
  for (const auto &scope : {context.database, context.schema}) {
    const auto name = namePart(scope);
    if (!name.isEmpty())
      parts << name;
  }
  const auto action = namePart(purpose);
  parts << (action.isEmpty() ? QString("导出") : action) << time.toString("yyyyMMdd-HHmmss");
  auto stem = parts.join('-');
  static const QRegularExpression reserved(
      R"(^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(?:\.|$))",
      QRegularExpression::CaseInsensitiveOption);
  if (reserved.match(stem).hasMatch())
    stem.prepend('_');
  return stem;
}

QString chooseExportFile(QWidget *parent, const QString &title, const ExportContext &context,
                         const QString &purpose, const QString &filters, QString *selectedFilter,
                         QFileDialog::Options options) {
  QFileDialog picker(parent, title, exportDirectory(parent), filters);
  picker.setOptions(options);
  picker.setAcceptMode(QFileDialog::AcceptSave);
  picker.setFileMode(QFileDialog::AnyFile);
  if (selectedFilter && !selectedFilter->isEmpty())
    picker.selectNameFilter(*selectedFilter);
  const auto stem = exportStem(context, purpose);
  auto suffix = suffixFor(picker.selectedNameFilter());
  picker.setDefaultSuffix(suffix);
  picker.selectFile(filename(stem, suffix));
  QObject::connect(&picker, &QFileDialog::filterSelected, &picker, [&](const QString &filter) {
    const auto current = QFileInfo(picker.selectedFiles().value(0)).fileName();
    const auto previous = filename(stem, suffix);
    suffix = suffixFor(filter);
    picker.setDefaultSuffix(suffix);
    if (current == previous || current == stem)
      picker.selectFile(filename(stem, suffix));
  });
  if (picker.exec() != QDialog::Accepted)
    return {};
  auto path = picker.selectedFiles().value(0);
  const auto filter = picker.selectedNameFilter();
  const auto extension = suffixFor(filter);
  // Native dialogs can defer reporting the selected filter until acceptance.
  if (!path.isEmpty() && extension != suffix &&
      QFileInfo(path).fileName() == filename(stem, suffix)) {
    const auto corrected = QFileInfo(path).dir().filePath(filename(stem, extension));
    if (!(options & QFileDialog::DontConfirmOverwrite) && QFileInfo::exists(corrected) &&
        quesail::ui::MessageDialog::question(parent, "替换文件",
                                             quesail::trText(QStringLiteral("是否替换已有文件？\n%1")).arg(corrected),
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes)
      return {};
    path = corrected;
  }
  if (selectedFilter)
    *selectedFilter = filter;
  return path;
}

QString loadLastResultExportFilter(const QString &availableFilters) {
  const QStringList choices = availableFilters.split(QStringLiteral(";;"), Qt::SkipEmptyParts);
  QSettings settings;
  const QString saved = settings.value(QStringLiteral("exports/lastResultFormatFilter")).toString().trimmed();
  if (!saved.isEmpty() && choices.contains(saved))
    return saved;
  return choices.isEmpty() ? QStringLiteral("CSV (*.csv)") : choices.first();
}

void saveLastResultExportFilter(const QString &selectedFilter) {
  const QString clean = selectedFilter.trimmed();
  if (clean.isEmpty())
    return;
  QSettings settings;
  settings.setValue(QStringLiteral("exports/lastResultFormatFilter"), clean);
}

QString exportCachedResult(QWidget *parent, const QueryResult &result,
                           const ExportContext &context, const QString &purpose,
                           DatabaseKind kind, QString tableName, const TableDefinition *tableDefinition) {
  const bool generic = isGenericJdbc(kind);
  const QString extra = QStringLiteral(";;Excel (*.xlsx);;Markdown (*.md);;HTML (*.html);;NDJSON (*.ndjson)");
  const QString filters=(kind==DatabaseKind::Phoenix ? QStringLiteral("CSV (*.csv);;JSON (*.json);;SQL UPSERT (*.sql)")
      : isRedisFamily(kind) || (generic && cachedSqlDialect(kind,result)==DatabaseKind::Unknown)
      ? QStringLiteral("CSV (*.csv);;JSON (*.json)")
      : QStringLiteral("CSV (*.csv);;JSON (*.json);;SQL INSERT (*.sql)")) + extra;
  QString filter = loadLastResultExportFilter(filters);
  const auto path = chooseExportFile(parent, "导出当前缓存结果", context, purpose,
                                     filters, &filter);
  if (path.isEmpty())
    return {};
  saveLastResultExportFilter(filter);
  const auto format = filter.startsWith("Excel") ? ResultExportFormat::Xlsx
                    : filter.startsWith("Markdown") ? ResultExportFormat::Markdown
                    : filter.startsWith("HTML") ? ResultExportFormat::Html
                    : filter.startsWith("NDJSON") ? ResultExportFormat::Ndjson
                    : filter.startsWith("JSON") ? ResultExportFormat::Json
                    : filter.startsWith("SQL") ? ResultExportFormat::Sql
                                                : ResultExportFormat::Csv;
  if (format==ResultExportFormat::Sql && kind==DatabaseKind::IoTDb) {
    ConnectionProfile profile;
    profile.driver=kind;
    profile.iotdbTable=context.iotdbTable;
    CatalogNode target;
    if (tableDefinition) target=tableDefinition->node;
    target.database=context.database;
    bool accepted=false;
    if (profile.iotdbTable && target.database.isEmpty()) {
      target.database=QInputDialog::getText(parent,"IoTDB 目标数据库","数据库名称：",QLineEdit::Normal,{},&accepted);
      if (!accepted) return {};
    }
    target.object=QInputDialog::getText(parent,profile.iotdbTable?"IoTDB 目标表":"IoTDB 目标设备",
        profile.iotdbTable?"表名称：":"设备完整路径（root.…）：",QLineEdit::Normal,
        tableDefinition?tableDefinition->node.object:tableName,&accepted);
    if (!accepted) return {};
    const auto definition=tableDefinition?std::optional<TableDefinition>(*tableDefinition):std::nullopt;
    auto work=[profile,target,result,definition,path](const TaskContext& task) {
        return exportIoTDbCachedSql(path,profile,target,result,definition?&*definition:nullptr,task);
    };
    if (auto* tasks=backgroundTasksFor(parent)) {
        QString rejection;
        if (tasks->submit({purpose,path,{},path},std::move(work),&rejection).isEmpty())
            throw std::runtime_error(rejection.toStdString());
    } else work({cancellation(),{}});
    return path;
  }
  QString schema=(isTrinoFamily(kind) || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql || kind==DatabaseKind::Hive || quesail::usesSparkObjectDialect(kind) || kind==DatabaseKind::DuckDb || kind==DatabaseKind::Phoenix) ? context.schema : QString{};
  const auto database=(isTrinoFamily(kind) || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql || quesail::usesSparkObjectDialect(kind)) ? context.database : QString{};
  if (kind==DatabaseKind::CnosDb || kind==DatabaseKind::Tdengine || kind==DatabaseKind::Impala || kind==DatabaseKind::ClickHouse || kind==DatabaseKind::Databend || hasOlapWorkbench(kind) || analyticalJdbcDatabaseScope(kind)) schema=context.database;
  bool identityInsert = false;
  QueryResult exported = result;
  if (format == ResultExportFormat::Sql) {
    if (generic) schema=context.schema;
    if (tableDefinition) {
      schema = kind==DatabaseKind::CnosDb || kind==DatabaseKind::Tdengine || kind==DatabaseKind::Impala || kind==DatabaseKind::ClickHouse || kind==DatabaseKind::Databend || hasOlapWorkbench(kind) || analyticalJdbcDatabaseScope(kind) ? tableDefinition->node.database : tableDefinition->node.schema;
      auto complete = projectTableInsert(result, *tableDefinition, kind);
      exported = std::move(complete.result);
      identityInsert = complete.identityInsert;
    }
    bool accepted = false;
    tableName = QInputDialog::getText(parent, "SQL 目标表",
        schema.isEmpty() ? QString("目标表名称（不含 Schema，按当前数据库方言生成）：")
                         : quesail::trText(QString("目标表名称（Schema 为 %1）：")).arg(schema),
        QLineEdit::Normal, tableName, &accepted);
    if (!accepted)
      return {};
  }
  quesail::ExportOptions exportOpts;
  exportOpts.minimalIdentifierQuoting = parent &&
      (parent->property("quesailMinimalQuoting").toBool() ||
       (parent->window() && parent->window()->property("quesailMinimalQuoting").toBool()));
  if (format == ResultExportFormat::Csv && parent) {
    const QVariant csvNullProp = parent->property("quesailCsvNullText").isValid()
        ? parent->property("quesailCsvNullText")
        : (parent->window() ? parent->window()->property("quesailCsvNullText") : QVariant{});
    if (csvNullProp.isValid())
      exportOpts.csvNullText = csvNullProp.toString();
  }
  if (format == ResultExportFormat::Xlsx) {
    if (tableDefinition) {
      QHash<QString, QString> commentMap;
      for (const auto &col : tableDefinition->columns)
        commentMap.insert(col.name, col.comment);
      for (const auto &colName : exported.columns)
        exportOpts.columnComments << commentMap.value(colName);
    } else if (parent && parent->property("quesailExportColumnComments").isValid()) {
      exportOpts.columnComments = parent->property("quesailExportColumnComments").toStringList();
    }
    if (parent && parent->property("quesailXlsxHeaderMode").isValid()) {
      const int mode = qBound(0, parent->property("quesailXlsxHeaderMode").toInt(), 2);
      exportOpts.xlsxHeaderMode = static_cast<quesail::XlsxHeaderMode>(mode);
    } else {
      const QStringList headerChoices{
          QStringLiteral("仅字段名"),
          QStringLiteral("字段名（注释）"),
          QStringLiteral("两行表头（字段名 + 注释）")};
      bool accepted = false;
      const QString picked = QInputDialog::getItem(
          parent, QStringLiteral("Excel 表头样式"),
          QStringLiteral("选择导出的表头格式："), headerChoices, 0, false, &accepted);
      if (!accepted)
        return {};
      const int idx = headerChoices.indexOf(picked);
      exportOpts.xlsxHeaderMode = static_cast<quesail::XlsxHeaderMode>(qMax(0, idx));
    }
  }
  if (auto* tasks = backgroundTasksFor(parent)) {
    QString rejection;
    const auto output = QFileInfo(path).absoluteFilePath();
    const auto id = tasks->submit({purpose, output, {}, output},
        [exported = std::move(exported), format, kind, tableName, output, schema, identityInsert, database, exportOpts](const TaskContext& task) {
          return exportResultFile(output, exported, format, kind, tableName, task, schema, identityInsert, database, exportOpts);
        }, &rejection);
    if (id.isEmpty()) throw std::runtime_error(rejection.toStdString());
  } else {
    exportResultFile(path, exported, format, kind, tableName, {cancellation(), {}}, schema, identityInsert, database, exportOpts);
  }
  return path;
}

QString resolvePersistentBackupDirectory(const QString &configuredDir,
                                         const QString &lastUsedDir,
                                         const QString &fallbackDir) {
  auto validDir = [](const QString &raw) -> QString {
    const QString cleaned = raw.trimmed();
    if (cleaned.isEmpty())
      return {};
    for (const QChar ch : cleaned) {
      if (ch.unicode() < 32)
        return {};
    }
    const QString normalized = QDir::cleanPath(cleaned);
    const QFileInfo info(normalized);
    if (info.exists() && info.isDir())
      return info.absoluteFilePath();
    return {};
  };

  for (const QString &candidate : {configuredDir, lastUsedDir, fallbackDir}) {
    const QString resolved = validDir(candidate);
    if (!resolved.isEmpty())
      return resolved;
  }
  const QString fb = fallbackDir.trimmed();
  return fb.isEmpty() ? QString{} : QDir::cleanPath(fb);
}
} // namespace quesail::ui
