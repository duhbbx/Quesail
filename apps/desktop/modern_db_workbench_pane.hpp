#pragma once

#include "workspace_pane.hpp"
#include "quesail/modern_db_features.hpp"

#include <QJsonObject>
#include <QVector>
#include <functional>

class QFrame;
class QLabel;
class QPaintEvent;
class QStackedWidget;
class QTabWidget;
class SqlEditor;

namespace quesail::ui {
class Button;
class CheckBox;
class DecimalInput;
class MultiLineInput;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * Custom theme-aware 2D canvas widget rendering parsed WKT / EWKT geometries
 * with coordinate grid, bounding box, vertices, polylines, and polygons.
 */
class PostGisCanvasWidget final : public QWidget {
    Q_OBJECT

public:
    explicit PostGisCanvasWidget(QWidget *parent = nullptr);

    void setGeometry(const quesail::ParsedWktGeometry &geometry);
    const quesail::ParsedWktGeometry &geometry() const { return geometry_; }
    void refreshTheme();

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    quesail::ParsedWktGeometry geometry_;
};

/**
 * Multi-tab workbench pane for modern database kernel capabilities:
 * MySQL lock-free DDL prediction, PostgreSQL multimodal extensions,
 * materialized view refresh/rewrite, and Oracle 23ai native features.
 */
class ModernDbWorkbenchPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit ModernDbWorkbenchPane(std::function<void(QString)> openQuery, QWidget *parent = nullptr);
    ~ModernDbWorkbenchPane() override;

    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);

    PostGisCanvasWidget *postGisCanvas() const { return postGisCanvas_; }
    QTabWidget *tabWidget() const { return tabs_; }

private:
    QWidget *buildMysqlDdlTab();
    QWidget *buildPgMultimodalTab();
    QWidget *buildMaterializedViewTab();
    QWidget *buildOracle23aiTab();

    void runMysqlDdlAnalysis();
    void updatePgMultimodalPreview();
    void updateMaterializedViewPreview();
    void updateOracle23aiPreview();
    void applyThemeStyles();
    void applyBadgeColors(QLabel *label, const QString &bg, const QString &fg, const QString &border);
    void sendSqlToQuery(const QString &sql);
    void copySqlToClipboard(const QString &sql);
    void openVectorWorkbench();
    void openDynamoDbQueryDialog();
    void openHBaseScannerDialog();
    void openMeilisearchTuningDialog();

    std::function<void(QString)> openQuery_;
    QTabWidget *tabs_ = nullptr;
    QVector<QFrame *> cardFrames_;

    // Tab 1: MySQL Lock-Free DDL
    quesail::ui::Select *mysqlVersionSelect_ = nullptr;
    quesail::ui::Select *mysqlPresetSelect_ = nullptr;
    quesail::ui::Button *mysqlAnalyzeButton_ = nullptr;
    SqlEditor *mysqlInputEditor_ = nullptr;
    QLabel *mysqlAlgoBadge_ = nullptr;
    QLabel *mysqlLockBadge_ = nullptr;
    QLabel *mysqlCopyBadge_ = nullptr;
    QLabel *mysqlDmlBadge_ = nullptr;
    QLabel *mysqlSummaryLabel_ = nullptr;
    QLabel *mysqlDetailLabel_ = nullptr;
    SqlEditor *mysqlSuggestedEditor_ = nullptr;
    quesail::MysqlDdlLockImpact lastMysqlImpact_;

    // Tab 2: PostgreSQL Multimodal
    quesail::ui::Select *pgModeSelect_ = nullptr;
    quesail::ui::TextInput *pgSchemaEdit_ = nullptr;
    quesail::ui::TextInput *pgTableEdit_ = nullptr;
    quesail::ui::TextInput *pgColumnEdit_ = nullptr;
    QStackedWidget *pgModeStack_ = nullptr;
    // pgvector
    quesail::ui::Select *pgVecIndexSelect_ = nullptr;
    quesail::ui::Select *pgVecMetricSelect_ = nullptr;
    quesail::ui::NumberInput *pgVecMSpin_ = nullptr;
    quesail::ui::NumberInput *pgVecEfSpin_ = nullptr;
    quesail::ui::NumberInput *pgVecListsSpin_ = nullptr;
    quesail::ui::NumberInput *pgVecTopKSpin_ = nullptr;
    quesail::ui::TextInput *pgVecSelectColsEdit_ = nullptr;
    quesail::ui::TextInput *pgVecLiteralEdit_ = nullptr;
    // jsonb
    quesail::ui::CheckBox *pgJsonbPathOpsCheck_ = nullptr;
    // tsvector
    quesail::ui::TextInput *pgFtsLangEdit_ = nullptr;
    quesail::ui::TextInput *pgFtsQueryEdit_ = nullptr;
    // timescale
    quesail::ui::TextInput *pgTsSegmentEdit_ = nullptr;
    quesail::ui::TextInput *pgTsOrderEdit_ = nullptr;
    quesail::ui::TextInput *pgTsCompressEdit_ = nullptr;
    quesail::ui::TextInput *pgTsDropEdit_ = nullptr;
    // postgis
    quesail::ui::DecimalInput *pgGisLonSpin_ = nullptr;
    quesail::ui::DecimalInput *pgGisLatSpin_ = nullptr;
    quesail::ui::NumberInput *pgGisSridSpin_ = nullptr;
    quesail::ui::NumberInput *pgGisLimitSpin_ = nullptr;
    quesail::ui::Select *pgGisPresetSelect_ = nullptr;
    quesail::ui::MultiLineInput *pgGisWktEdit_ = nullptr;
    QLabel *pgGisStatusLabel_ = nullptr;
    PostGisCanvasWidget *postGisCanvas_ = nullptr;
    SqlEditor *pgPreviewEditor_ = nullptr;

    // Tab 3: Materialized View Refresh & Query Rewrite
    quesail::ui::Select *mvEngineSelect_ = nullptr;
    quesail::ui::TextInput *mvSchemaEdit_ = nullptr;
    quesail::ui::TextInput *mvBaseTableEdit_ = nullptr;
    quesail::ui::TextInput *mvNameEdit_ = nullptr;
    quesail::ui::CheckBox *mvPgConcurrentlyCheck_ = nullptr;
    quesail::ui::CheckBox *mvOracleRowIdCheck_ = nullptr;
    quesail::ui::CheckBox *mvOracleNewValuesCheck_ = nullptr;
    quesail::ui::CheckBox *mvOracleRewriteCheck_ = nullptr;
    SqlEditor *mvPreviewEditor_ = nullptr;

    // Tab 4: Oracle 23ai Native Features
    quesail::ui::Select *oraTemplateSelect_ = nullptr;
    quesail::ui::TextInput *oraSchemaEdit_ = nullptr;
    quesail::ui::TextInput *oraPrimaryNameEdit_ = nullptr;
    quesail::ui::TextInput *oraSecondaryNameEdit_ = nullptr;
    quesail::ui::TextInput *oraTertiaryNameEdit_ = nullptr;
    quesail::ui::NumberInput *oraAccuracySpin_ = nullptr;
    QLabel *oraPrimaryLabel_ = nullptr;
    QLabel *oraSecondaryLabel_ = nullptr;
    QLabel *oraTertiaryLabel_ = nullptr;
    QLabel *oraAccuracyLabel_ = nullptr;
    SqlEditor *oraPreviewEditor_ = nullptr;
};
