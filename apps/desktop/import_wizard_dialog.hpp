#pragma once

#include "components.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/table_design.hpp"
#include "quesail/tabular_import.hpp"
#include <QHash>
#include <QList>
#include <QStringList>
#include <QVector>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QTabWidget;
class QTableView;
class QThread;

class ImportMappingModel;
class ImportPreviewModel;
class TabularSourceOptionsBar;

class ImportWizardDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    enum class ImportConflictMode {
        FailOnConflict,
        IgnoreDuplicates,
        UpsertByPrimaryKey
    };

    ImportWizardDialog(const quesail::ConnectionProfile &profile,
                       const quesail::CatalogNode &tableNode,
                       const quesail::TableDefinition &tableDef,
                       QWidget *parent = nullptr);
    static QString formatImportSourceBanner(const QString &filePath);
    static QString formatImportBatchBanner(const QStringList &filePaths);
    QStringList selectedSourceFiles() const { return batchSourceFiles_; }
    quesail::TaskSpec buildBackgroundTaskSpec(const QString &scope) const;
    QJsonObject captureOriginSnapshot() const;
    void applyOriginSnapshot(const QJsonObject &snapshot);

    struct CsvParsedCell {
        QString text;
        bool quoted = false;
    };
    static QVector<CsvParsedCell> parseCsvLineWithQuotes(const QString &line, QChar delimiter = QLatin1Char(','));
    static QVariant resolveImportedCellValue(const CsvParsedCell &cell,
                                             bool unquotedEmptyAsNull = true,
                                             bool allEmptyAsNull = true);
    static QVariant normalizeEuropeanDecimal(const QVariant &value,
                                             const QString &targetColumnType,
                                             bool enabled);
    ~ImportWizardDialog() override;

    void reject() override;

    bool importedAny() const { return importedRows_ > 0; }
    qint64 importedRows() const { return importedRows_; }
    qint64 failedRows() const { return failedRows_; }

    static QString buildInsertPreviewSql(quesail::DatabaseKind kind,
                                         const QString &schema,
                                         const QString &table,
                                         const QStringList &targetColumns,
                                         const QList<QStringList> &sampleRows,
                                         bool emptyAsNull,
                                         bool useTransaction = true,
                                         int maxRows = 20,
                                         bool ignoreDuplicates = false);
    static QString buildInsertPreviewSql(quesail::DatabaseKind kind,
                                         const QString &schema,
                                         const QString &table,
                                         const QStringList &targetColumns,
                                         const QList<QStringList> &sampleRows,
                                         bool emptyAsNull,
                                         bool useTransaction,
                                         int maxRows,
                                         ImportConflictMode conflictMode,
                                         const QStringList &primaryKeyColumns = {});
    struct CsvNewTablePlan {
        bool valid = false;
        QString tableName;
        QString createTableSql;
        QStringList columnNames;
        QStringList columnTypes;
        QString error;
    };
    static CsvNewTablePlan planCsvNewTableImport(quesail::DatabaseKind kind,
                                                 const QString &schema,
                                                 const QString &csvFilePath,
                                                 const QString &customTableName,
                                                 const QStringList &headers,
                                                 const QList<QStringList> &sampleRows);

signals:
    void openSqlInNewQueryRequested(const QString &sql);

private:
    struct LoadedSourcePreview {
        quesail::TabularSourceFormat resolvedFormat = quesail::TabularSourceFormat::Csv;
        QString detectedEncoding = QStringLiteral("UTF-8");
        bool isXlsx = false;
        QStringList sheets;
        int selectedSheet = 0;
        QChar detectedDelimiter = QLatin1Char(',');
        QStringList columns;
        QVector<QVector<QVariant>> rows;
        int totalRowsEstimate = 0;
        bool truncated = false;
        QString error;
    };

    void chooseFile();
    void editSelectedColumnTransform();
    void saveTemplate();
    void loadTemplate();
    void chooseRejectedRowsPath();
    void reloadPreview();
    void applyLoadedPreview(quint64 generation, const LoadedSourcePreview &preview);
    void updateControls();
    void updateSqlPreview();
    void startImport();
    void stopImport();
    void finishImport(const quesail::TabularImportResult &result);
    void appendLogLine(const QString &line);
    quesail::TabularSourceOptions currentSourceOptions(int sheetIndex = 0) const;
    QVector<quesail::TabularColumnMapping> buildTabularMappings() const;

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode tableNode_;
    quesail::TableDefinition tableDef_;

    quesail::ui::TextInput *filePath_ = nullptr;
    QStringList batchSourceFiles_;
    QLabel *globalSourceBanner_ = nullptr;
    quesail::ui::PushButton *browseButton_ = nullptr;
    QLabel *sheetLabel_ = nullptr;
    quesail::ui::Select *sheetSelect_ = nullptr;
    QLabel *delimiterLabel_ = nullptr;
    quesail::ui::Select *delimiterSelect_ = nullptr;
    quesail::ui::CheckBox *firstRowHeader_ = nullptr;
    quesail::ui::CheckBox *emptyAsNull_ = nullptr;
    quesail::ui::CheckBox *commaDecimal_ = nullptr;
    quesail::ui::CheckBox *useTransaction_ = nullptr;
    quesail::ui::CheckBox *stopOnError_ = nullptr;
    quesail::ui::CheckBox *ignoreDuplicates_ = nullptr;
    quesail::ui::Select *conflictModeSelect_ = nullptr;
    TabularSourceOptionsBar *optionsBar_ = nullptr;

    QTabWidget *tabs_ = nullptr;
    QTableView *mappingView_ = nullptr;
    QTableView *previewView_ = nullptr;
    QWidget *sqlPreviewPage_ = nullptr;
    QPlainTextEdit *sqlPreviewEdit_ = nullptr;
    quesail::ui::PushButton *copyImportSqlButton_ = nullptr;
    quesail::ui::PushButton *openImportSqlButton_ = nullptr;
    ImportMappingModel *mappingModel_ = nullptr;
    ImportPreviewModel *previewModel_ = nullptr;
    quesail::ui::PushButton *autoMapButton_ = nullptr;
    quesail::ui::PushButton *clearMapButton_ = nullptr;
    quesail::ui::PushButton *transformButton_ = nullptr;
    quesail::ui::PushButton *saveTemplateButton_ = nullptr;
    quesail::ui::PushButton *loadTemplateButton_ = nullptr;
    quesail::ui::PushButton *rejectedPathButton_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QVector<QVector<QVariant>> previewRows_;
    QHash<QString, quesail::TabularColumnTransform> columnTransforms_;
    QString rejectedRowsPath_;

    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPlainTextEdit *errorLog_ = nullptr;

    quesail::ui::PushButton *startButton_ = nullptr;
    quesail::ui::PushButton *stopButton_ = nullptr;
    quesail::ui::PushButton *closeButton_ = nullptr;

    quesail::TabularSourceFormat resolvedFormat_ = quesail::TabularSourceFormat::Auto;
    bool isXlsx_ = false;
    bool previewLoaded_ = false;
    bool loadingPreview_ = false;
    bool importing_ = false;
    quint64 previewGeneration_ = 0;
    qint64 importedRows_ = 0;
    qint64 failedRows_ = 0;

    quesail::Cancellation previewCancel_;
    quesail::Cancellation importCancel_;
    QThread *previewThread_ = nullptr;
    QThread *importThread_ = nullptr;
};
