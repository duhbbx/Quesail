#pragma once

#include "data_transfer_pane.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "migration_copilot_panel.hpp"
#include "migration_report_dashboard.hpp"
#include "migration_report_pdf.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/table_design.hpp"
#include "quesail/ui_theme.hpp"
#include <QAbstractTableModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QWaitCondition>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>


namespace quesail::desktop::data_transfer_detail {

constexpr int kMaxTooltipChars = 1024;
constexpr int kMaxDisplayChars = 512;
constexpr int kMaxDdlPreviewChars = 256 * 1024;
constexpr int kMaxLogLines = 2000;
constexpr int kMaxPortraitRows = 1000;

QString defaultAiRisksPrompt();
QString truncateBounded(const QString &text, int maxChars);
void startSizedWorkerThread(QThread *thread);
QString objectIconKeyForKind(quesail::MigrationObjectKind kind);
quesail::sql::compiler::Dialect highlightDialectForDriver(quesail::DatabaseKind kind);
void applyBadgeStyle(QLabel *label, const QString &text, const QString &kind);
QString preCheckSeverityLabel(const quesail::PreCheckItem &item);
QString selectionModeLabel(quesail::ObjectSelectionMode mode);
QString objectConflictLabel(quesail::ObjectConflictPolicy policy);
QString dataConflictLabel(quesail::DataConflictPolicy policy);
QString defaultSchemaHintForProfile(const quesail::ConnectionProfile &profile);
QString errorStatusDisplay(const quesail::MigrationErrorRecord &err);
QString resultStatusLabel(const QString &status);
std::optional<quesail::AiModelRequest> resolveRemoteAiRequest(const QString &dataDirectory);
QString makeTableDataObjectKey(const QString &schema, const QString &tableName);
quesail::MigrationObjectPlan *findObjectPlanMutable(quesail::MigrationTaskPlan &plan, const QString &objectKey);
const quesail::MigrationObjectPlan *findObjectPlanConst(const quesail::MigrationTaskPlan &plan,
                                                        const QString &objectKey);
quesail::MigrationObjectPlan *findTablePlanForDataKey(quesail::MigrationTaskPlan &plan, const QString &objectKey);
const quesail::MigrationObjectPlan *findTablePlanForDataKeyConst(const quesail::MigrationTaskPlan &plan,
                                                                  const QString &objectKey);
quesail::TableSubObjectPlan *findSubObjectPlanMutable(quesail::MigrationTaskPlan &plan,
                                                      const QString &subKey,
                                                      quesail::MigrationObjectPlan **parentOut = nullptr);
const quesail::TableSubObjectPlan *findSubObjectPlanConst(const quesail::MigrationTaskPlan &plan,
                                                          const QString &subKey,
                                                          const quesail::MigrationObjectPlan **parentOut = nullptr);
void syncTableSplitDdlFromSubObjects(quesail::MigrationObjectPlan &tableObj);
QString displayTargetDdlForObject(const quesail::MigrationObjectPlan &obj);
const quesail::MigrationObjectResult *findReportResultByKey(const quesail::MigrationTaskReport &report,
                                                             const QString &objectKey);
QString formatDurationMs(qint64 elapsedMs);
QString extractStepIdFromCurrentStep(const QString &currentStep);
QString inferLogLevel(const QString &msg, int errorCount);
QString formatTaskLogLine(const quesail::MigrationTaskLogEntry &entry);
QString taskStatusBadgeKind(quesail::MigrationTaskStatus status);
QString generateUniqueTaskId(const QVector<quesail::MigrationTaskRecord> &existing);

} // namespace quesail::desktop::data_transfer_detail

class DataTransferPane::PortraitDetailModel final : public QAbstractTableModel {
public:
public:
    struct Row {
        QString category;
        QString schema;
        QString objectName;
        QString kindLabel;
        QString iconKey;
        QString metric;
        QString detail;
        QString severity; // "normal" / "warning" / "danger" / "accent"
    };
    explicit PortraitDetailModel(QObject *parent = nullptr);
    void setPortrait(const quesail::SourceDatabasePortrait &portrait, const QString &filterKey);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    QVector<Row> rows_;
};

class DataTransferPane::PreCheckModel final : public QAbstractTableModel {
public:
    explicit PreCheckModel(QObject *parent = nullptr);
    void setItems(QVector<quesail::PreCheckItem> *items);
    void refresh();
    quesail::PreCheckItem *itemAt(int row);
    const quesail::PreCheckItem *itemAt(int row) const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    QVector<quesail::PreCheckItem> *items_ = nullptr;
};

class DataTransferPane::ObjectPlanModel final : public QAbstractTableModel {
public:
public:
    struct RowEntry {
        int planIndex = -1;
        int subIndex = -1;    // >= 0 for Stage 4 sub-objects
        bool isDataRow = false; // true for Stage 3 TableData
        int stageOrder = 2;
    };
    explicit ObjectPlanModel(bool compactPreview = false, QObject *parent = nullptr);
    void setPlan(quesail::MigrationTaskPlan *plan);
    void setFilters(const QString &kindKey, const QString &schemaFilter, const QString &searchText,
                    bool onlySelected = false, const QString &previewCategory = {}, int stageFilter = 0);
    void setAllVisibleChecked(bool checked);
    void refreshObjectByKey(const QString &objectKey);
    QString entryKey(const RowEntry &entry) const;
    QString entryKeyAtVisibleRow(int row) const;
    int visibleRowForKey(const QString &objectKey) const;
    bool isDataRowAtVisibleRow(int row) const;
    quesail::TableSubObjectPlan *subObjectAtVisibleRow(int row);
    const quesail::TableSubObjectPlan *subObjectAtVisibleRow(int row) const;
    quesail::MigrationObjectPlan *objectAtVisibleRow(int row);
    const quesail::MigrationObjectPlan *objectAtVisibleRow(int row) const;
    int totalFlattenedCount() const;
    int selectedCount() const;
    qint64 selectedBytes() const;
    qint64 selectedRows() const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    void rebuildFilter();
    bool compactPreview_ = false;
    quesail::MigrationTaskPlan *plan_ = nullptr;
    QString kindFilter_;
    QString schemaFilter_;
    QString searchFilter_;
    QString previewCategory_;
    int stageFilter_ = 0;
    bool onlySelected_ = false;
    int allEntriesCount_ = 0;
    QVector<RowEntry> visibleEntries_;
};

class DataTransferPane::ColumnMappingModel final : public QAbstractTableModel {
public:
    explicit ColumnMappingModel(QObject *parent = nullptr);
    void setObjectPlan(quesail::MigrationObjectPlan *obj, const quesail::ConnectionProfile *targetProfile);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    void regenerateTargetDdl();
    quesail::MigrationObjectPlan *obj_ = nullptr;
    const quesail::ConnectionProfile *targetProfile_ = nullptr;
};

class DataTransferPane::AiChangesModel final : public QAbstractTableModel {
public:
    explicit AiChangesModel(QObject *parent = nullptr);
    void setChanges(QVector<quesail::AiConversionChange> *changes);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    QVector<quesail::AiConversionChange> *changes_ = nullptr;
};

class DataTransferPane::ErrorQueueModel final : public QAbstractTableModel {
public:
    explicit ErrorQueueModel(QObject *parent = nullptr);
    void setErrors(QVector<quesail::MigrationErrorRecord> *errors);
    void setFilters(int categoryValue, const QString &kindKey, const QString &searchText);
    void refresh();
    quesail::MigrationErrorRecord *errorAtVisibleRow(int row);
    const quesail::MigrationErrorRecord *errorAtVisibleRow(int row) const;
    int visibleRowForObject(const QString &schema, const QString &name) const;
    QSet<QString> checkedObjectKeys() const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    void rebuildFilter();
    QVector<quesail::MigrationErrorRecord> *errors_ = nullptr;
    QSet<QString> checkedKeys_;
    int categoryFilter_ = -1;
    QString kindFilter_;
    QString searchFilter_;
    QVector<int> visibleIndices_;
};

class DataTransferPane::VerificationTableModel final : public QAbstractTableModel {
public:
public:
    enum class Mode { ObjectCounts, RowCounts, Routines, SampledDiffs, ForeignKeys };
    explicit VerificationTableModel(Mode mode, QObject *parent = nullptr);
    void setDataFromVerification(const quesail::PostMigrationVerification &ver);
    void clear();
    QPair<QString, QString> schemaAndNameAt(int row) const;
    const quesail::SampledDataDiff *sampleDiffAtRow(int row) const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    Mode mode_;
    QVector<quesail::ObjectCountCheck> objectCounts_;
    QVector<quesail::TableRowCountCheck> rowCounts_;
    QVector<quesail::RoutineCompileCheck> routines_;
    QVector<quesail::SampledDataDiff> samples_;
    QVector<quesail::ForeignKeyIntegrityCheck> foreignKeys_;
};

class DataTransferPane::ReportObjectModel final : public QAbstractTableModel {
public:
    explicit ReportObjectModel(QObject *parent = nullptr);
    void setObjects(QVector<quesail::MigrationObjectResult> objects);
    void setAllObjects(QVector<quesail::MigrationObjectResult> objects);
    void upsertObject(const quesail::MigrationObjectResult &item);
    const quesail::MigrationObjectResult *objectAtVisibleRow(int row) const;
    int totalCount() const;
    int completedCount() const;
    void setFilters(const QString &kindKey, const QString &statusFilter, const QString &searchText);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    bool matchesFilter(const quesail::MigrationObjectResult &o) const;
    void rebuildFilter();
    QVector<quesail::MigrationObjectResult> objects_;
    QHash<QString, int> indexByKey_;
    QString kindFilter_;
    QString statusFilter_;
    QString searchFilter_;
    QVector<int> visibleIndices_;
};

class DataTransferPane::MigrationTaskListModel final : public QAbstractTableModel {
public:
    explicit MigrationTaskListModel(QObject *parent = nullptr);
    void setTasks(QVector<quesail::MigrationTaskRecord> tasks);
    QStringList checkedVisibleTaskIds() const;
    void setAllVisibleChecked(bool checked);
    void clearChecked();
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
    void setFilter(const QString &search, const QString &statusKey);
    const quesail::MigrationTaskRecord *taskAtRow(int row) const;
    int rowForTaskId(const QString &taskId) const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    void rebuildFilter();
    QVector<quesail::MigrationTaskRecord> allTasks_;
    QString search_;
    QString statusKey_;
    QVector<int> visibleIndices_;
    QSet<QString> checkedTaskIds_;
};
