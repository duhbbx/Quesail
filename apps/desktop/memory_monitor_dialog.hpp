#pragma once

#include "quesail/memory_diagnostics.hpp"
#include <QDialog>
#include <QVector>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;
class QToolButton;

struct MemoryBreakdownRow {
    QString category;
    QString detail;
    qint64 bytes = 0;
    qint64 itemCount = 0;
};

struct MetadataScopeRow {
    QString connection;
    QString driver;
    QString database;
    QString schema;
    int objectCount = 0;
    int columnCount = 0;
    qint64 estimatedBytes = 0;
    QString state;
    qint64 remainingTtlSec = -1;
};

struct WorkspaceMemorySnapshot {
    QVector<MemoryBreakdownRow> rows;
    QVector<MetadataScopeRow> metadataScopes;
    qint64 totalTrackedBytes = 0;
    int openTabs = 0;
    int activeSessions = 0;
    int activeTasks = 0;
    int openConnections = 0;
    bool primaryInstance = true;
    int runningInstanceCount = 1;
    QString dataDirectory;
};

class FlameGraphWidget;

class MemoryMonitorDialog final : public QDialog {
    Q_OBJECT
public:
    using SnapshotCollector = std::function<WorkspaceMemorySnapshot()>;
    using CleanupAction = std::function<QString()>;

    MemoryMonitorDialog(SnapshotCollector collectWorkspace,
                        CleanupAction clearInactiveResults,
                        CleanupAction clearMetadataCache,
                        QWidget *parent = nullptr,
                        CleanupAction refreshCurrentMetadata = {});
    ~MemoryMonitorDialog() override;

    void refreshOverview();
    void refreshSmoothness();

protected:
    void changeEvent(QEvent *event) override;

private:
    void startBackgroundJdbcInspection(bool triggerGc);
    void applyOverview(const quesail::ProcessMemoryInfo &process,
                       const WorkspaceMemorySnapshot &workspace,
                       const QVector<quesail::JdbcBridgeMemorySnapshot> &bridges);
    void updateTargetChoices(const QVector<quesail::JdbcBridgeMemorySnapshot> &bridges);
    void updateDiagnosticsGuide(const QVector<quesail::JdbcBridgeMemorySnapshot> &bridges);
    void startCpuProfiling();
    void applyProfileResult(const quesail::StackProfileResult &result);
    void exportFlameGraphHtml();
    void exportFoldedStacks();

    SnapshotCollector collectWorkspace_;
    CleanupAction clearInactiveResults_;
    CleanupAction clearMetadataCache_;
    CleanupAction refreshCurrentMetadata_;

    QTabWidget *tabs_ = nullptr;
    QLabel *processSummary_ = nullptr;
    QLabel *jreSummary_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTableWidget *breakdownTable_ = nullptr;
    QCheckBox *autoRefreshCheck_ = nullptr;
    QTimer *autoRefreshTimer_ = nullptr;
    QToolButton *refreshButton_ = nullptr;
    QToolButton *releaseResultsButton_ = nullptr;
    QToolButton *clearMetadataButton_ = nullptr;
    QToolButton *triggerGcButton_ = nullptr;
    QToolButton *releaseHeapButton_ = nullptr;

    QComboBox *profileDuration_ = nullptr;
    QComboBox *profileTarget_ = nullptr;
    QToolButton *startProfileButton_ = nullptr;
    QToolButton *resetZoomButton_ = nullptr;
    QToolButton *exportHtmlButton_ = nullptr;
    QToolButton *exportFoldedButton_ = nullptr;
    QLineEdit *flameSearch_ = nullptr;
    QLabel *profileStatus_ = nullptr;
    FlameGraphWidget *flameGraph_ = nullptr;
    QTableWidget *hotFramesTable_ = nullptr;
    QPlainTextEdit *diagnosticsGuide_ = nullptr;
    QToolButton *copyCommandsButton_ = nullptr;
    QLabel *smoothnessSummary_ = nullptr;
    QCheckBox *slowEventTraceCheck_ = nullptr;
    QToolButton *exportTraceButton_ = nullptr;
    QTableWidget *stallTable_ = nullptr;
    QTableWidget *slowEventsTable_ = nullptr;
    QPlainTextEdit *startupTimingView_ = nullptr;
    QLabel *metadataSummary_ = nullptr;
    QTableWidget *metadataScopesTable_ = nullptr;
    QPlainTextEdit *metadataTraceView_ = nullptr;
    QToolButton *refreshCurrentMetadataButton_ = nullptr;
    QToolButton *copyMetadataTraceButton_ = nullptr;

    quesail::StackProfileResult lastProfile_;
    QVector<quesail::JdbcBridgeMemorySnapshot> lastBridges_;
    WorkspaceMemorySnapshot lastWorkspace_;
    quesail::ProcessMemoryInfo lastProcess_;
    bool hasOverview_ = false;
    bool jdbcInspecting_ = false;
    bool profiling_ = false;
};
