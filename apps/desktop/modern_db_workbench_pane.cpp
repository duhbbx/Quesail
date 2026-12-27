#include "modern_db_workbench_pane.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "nosql_specialized_dialogs.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/postgres_materialized_view.hpp"
#include "quesail/ui_theme.hpp"
#include "vector_workbench_dialog.hpp"

#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kPgModeVector = 0;
constexpr int kPgModeJsonb = 1;
constexpr int kPgModeFts = 2;
constexpr int kPgModeTimescale = 3;
constexpr int kPgModePostGis = 4;

constexpr int kMvEnginePostgres = 0;
constexpr int kMvEngineOracle = 1;
constexpr int kMvEngineDameng = 2;

constexpr int kOraTemplateVector = 0;
constexpr int kOraTemplateJsonDuality = 1;
constexpr int kOraTemplatePropertyGraph = 2;

SqlEditor *makeSqlPreviewEditor(quesail::DatabaseKind kind, bool readOnly, QWidget *parent = nullptr) {
    auto *editor = new SqlEditor(parent);
    editor->setDiagnosticContext(kind);
    editor->setReadOnly(readOnly);
    editor->setMinimumHeight(130);
    return editor;
}

QFrame *makeCard(QVector<QFrame *> &registry, QWidget *parent = nullptr) {
    auto *card = new QFrame(parent);
    quesail::ui::styleCardPanel(card);
    registry.append(card);
    return card;
}

QString mysqlAlgorithmText(quesail::MysqlDdlAlgorithm algo) {
    switch (algo) {
    case quesail::MysqlDdlAlgorithm::Instant: return QStringLiteral("ALGORITHM=INSTANT");
    case quesail::MysqlDdlAlgorithm::Inplace: return QStringLiteral("ALGORITHM=INPLACE");
    case quesail::MysqlDdlAlgorithm::Copy: return QStringLiteral("ALGORITHM=COPY");
    case quesail::MysqlDdlAlgorithm::Unknown: break;
    }
    return quesail::trText(QStringLiteral("ALGORITHM=未知"));
}

QString mysqlLockText(quesail::MysqlDdlLockLevel lock) {
    switch (lock) {
    case quesail::MysqlDdlLockLevel::None: return QStringLiteral("LOCK=NONE");
    case quesail::MysqlDdlLockLevel::Shared: return QStringLiteral("LOCK=SHARED");
    case quesail::MysqlDdlLockLevel::Exclusive: return QStringLiteral("LOCK=EXCLUSIVE");
    case quesail::MysqlDdlLockLevel::Default: break;
    }
    return QStringLiteral("LOCK=DEFAULT");
}

} // namespace

// ---------------------------------------------------------------------------
// PostGisCanvasWidget
// ---------------------------------------------------------------------------

PostGisCanvasWidget::PostGisCanvasWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("postGisCanvasWidget"));
    setMinimumSize(280, 220);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void PostGisCanvasWidget::setGeometry(const quesail::ParsedWktGeometry &geometry) {
    geometry_ = geometry;
    update();
}

void PostGisCanvasWidget::refreshTheme() {
    update();
}

void PostGisCanvasWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!event)
        return;
    const auto type = event->type();
    if (type == QEvent::PaletteChange || type == QEvent::ApplicationPaletteChange ||
        type == QEvent::StyleChange || type == QEvent::LanguageChange) {
        update();
    }
}

void PostGisCanvasWidget::paintEvent(QPaintEvent *) {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QColor canvasBg(c.bgCanvas);
    const QColor surfaceBg(c.bgSurface);
    const QColor borderColor(c.border);
    const QColor gridColor(c.borderSubtle);
    const QColor textPrimary(c.textPrimary);
    const QColor textMuted(c.textMuted);
    const QColor strokeColor(ed.functionName);
    const QColor vertexColor(ed.identifierSchema);
    const QColor accentColor(c.accent);
    const QColor dangerColor(c.danger);

    painter.fillRect(rect(), canvasBg);

    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(borderColor, 1.0));
    painter.drawRoundedRect(frameRect, 6.0, 6.0);

    if (!geometry_.valid || geometry_.shapes.isEmpty()) {
        painter.setPen(geometry_.error.isEmpty() ? textMuted : dangerColor);
        const QString msg = geometry_.error.isEmpty()
            ? quesail::trText(QStringLiteral("输入合法 WKT / EWKT 几何文本即可预览空间图形"))
            : geometry_.error;
        painter.drawText(rect().adjusted(16, 16, -16, -16),
                         Qt::AlignCenter | Qt::TextWordWrap,
                         msg);
        return;
    }

    const QRectF plot = QRectF(rect()).adjusted(38.0, 28.0, -20.0, -32.0);
    if (plot.width() <= 16.0 || plot.height() <= 16.0)
        return;

    painter.fillRect(plot, surfaceBg);

    // Subtle 4x4 grid lines
    painter.setPen(QPen(gridColor, 1.0, Qt::DashLine));
    for (int i = 1; i < 4; ++i) {
        const double gx = plot.left() + plot.width() * (static_cast<double>(i) / 4.0);
        const double gy = plot.top() + plot.height() * (static_cast<double>(i) / 4.0);
        painter.drawLine(QPointF(gx, plot.top()), QPointF(gx, plot.bottom()));
        painter.drawLine(QPointF(plot.left(), gy), QPointF(plot.right(), gy));
    }

    painter.setPen(QPen(borderColor, 1.0));
    painter.drawRect(plot);

    double spanX = geometry_.maxX - geometry_.minX;
    double spanY = geometry_.maxY - geometry_.minY;
    if (spanX < 1e-9)
        spanX = 1.0;
    if (spanY < 1e-9)
        spanY = 1.0;

    const double padFactor = 0.12;
    const double worldMinX = geometry_.minX - spanX * padFactor;
    const double worldMaxX = geometry_.maxX + spanX * padFactor;
    const double worldMinY = geometry_.minY - spanY * padFactor;
    const double worldMaxY = geometry_.maxY + spanY * padFactor;
    const double effSpanX = std::max(1e-9, worldMaxX - worldMinX);
    const double effSpanY = std::max(1e-9, worldMaxY - worldMinY);

    const double scale = std::min(plot.width() / effSpanX, plot.height() / effSpanY);
    const double drawW = effSpanX * scale;
    const double drawH = effSpanY * scale;
    const double offsetX = plot.left() + (plot.width() - drawW) * 0.5;
    const double offsetY = plot.top() + (plot.height() - drawH) * 0.5;

    auto toScreen = [&](const quesail::GeoPoint &pt) -> QPointF {
        const double sx = offsetX + (pt.x - worldMinX) * scale;
        const double sy = offsetY + (worldMaxY - pt.y) * scale;
        return QPointF(sx, sy);
    };

    // Draw origin axes if 0 lies inside view range
    if (worldMinX <= 0.0 && worldMaxX >= 0.0) {
        const double ax = offsetX + (0.0 - worldMinX) * scale;
        painter.setPen(QPen(borderColor, 1.0, Qt::DotLine));
        painter.drawLine(QPointF(ax, plot.top()), QPointF(ax, plot.bottom()));
    }
    if (worldMinY <= 0.0 && worldMaxY >= 0.0) {
        const double ay = offsetY + (worldMaxY - 0.0) * scale;
        painter.setPen(QPen(borderColor, 1.0, Qt::DotLine));
        painter.drawLine(QPointF(plot.left(), ay), QPointF(plot.right(), ay));
    }

    const bool isPolygon = geometry_.typeName.contains(QLatin1String("POLYGON"));
    QColor fillColor(accentColor);
    fillColor.setAlpha(spec.isDark ? 56 : 38);

    for (const auto &shape : geometry_.shapes) {
        if (shape.isEmpty())
            continue;
        if (shape.size() == 1) {
            const QPointF p = toScreen(shape.front());
            painter.setPen(QPen(surfaceBg, 1.5));
            painter.setBrush(accentColor);
            painter.drawEllipse(p, 5.5, 5.5);
            continue;
        }
        QPolygonF poly;
        poly.reserve(shape.size());
        for (const auto &pt : shape)
            poly.append(toScreen(pt));

        if (isPolygon) {
            painter.setPen(QPen(strokeColor, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(fillColor);
            painter.drawPolygon(poly);
        } else {
            painter.setPen(QPen(strokeColor, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPolyline(poly);
        }

        painter.setPen(QPen(vertexColor, 1.2));
        painter.setBrush(surfaceBg);
        for (const QPointF &p : poly)
            painter.drawEllipse(p, 3.0, 3.0);
    }

    // Header & axis bounds annotations
    QFont infoFont = painter.font();
    infoFont.setPointSize(10);
    painter.setFont(infoFont);
    painter.setPen(textPrimary);
    const QString titleText = QStringLiteral("%1 (%2)")
                                  .arg(geometry_.typeName)
                                  .arg(geometry_.shapes.size());
    painter.drawText(QRectF(plot.left(), 4.0, plot.width(), 20.0),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     titleText);

    painter.setPen(textMuted);
    const QString xRange = QStringLiteral("X [%1, %2]")
                               .arg(QString::number(geometry_.minX, 'f', 3),
                                    QString::number(geometry_.maxX, 'f', 3));
    const QString yRange = QStringLiteral("Y [%1, %2]")
                               .arg(QString::number(geometry_.minY, 'f', 3),
                                    QString::number(geometry_.maxY, 'f', 3));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 4.0, plot.width() * 0.5, 22.0),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     xRange);
    painter.drawText(QRectF(plot.left() + plot.width() * 0.5, plot.bottom() + 4.0, plot.width() * 0.5, 22.0),
                     Qt::AlignRight | Qt::AlignVCenter,
                     yRange);
}

// ---------------------------------------------------------------------------
// ModernDbWorkbenchPane
// ---------------------------------------------------------------------------

ModernDbWorkbenchPane::ModernDbWorkbenchPane(std::function<void(QString)> openQuery, QWidget *parent)
    : WorkspacePane(parent), openQuery_(std::move(openQuery)) {
    setObjectName(QStringLiteral("modernDbWorkbenchPane"));
    // Matches sibling tool/workbench panes (FederatedQueryPane, GraphWorkbenchPane, etc.).
    kind = quesail::WorkspaceTabKind::Definition;

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(10, 10, 10, 10);
    rootLayout->setSpacing(8);

    auto *nosqlBar = new QHBoxLayout();
    nosqlBar->setSpacing(6);
    nosqlBar->addWidget(new QLabel(quesail::trText(QStringLiteral("NoSQL 专项工具")), this));
    auto *vecBtn = new Button(quesail::trText(QStringLiteral("向量检索工作台")), QStringLiteral("openVectorWorkbenchBtn"), Icon::Search, this);
    auto *dynBtn = new Button(quesail::trText(QStringLiteral("DynamoDB 查询")), QStringLiteral("openDynamoQueryBtn"), Icon::Query, this);
    auto *hbBtn = new Button(quesail::trText(QStringLiteral("HBase 扫描器")), QStringLiteral("openHBaseScannerBtn"), Icon::Tables, this);
    auto *meiliBtn = new Button(quesail::trText(QStringLiteral("Meilisearch 调优")), QStringLiteral("openMeiliTuningBtn"), Icon::Bi, this);
    nosqlBar->addWidget(vecBtn);
    nosqlBar->addWidget(dynBtn);
    nosqlBar->addWidget(hbBtn);
    nosqlBar->addWidget(meiliBtn);
    nosqlBar->addStretch(1);
    rootLayout->addLayout(nosqlBar);

    connect(vecBtn, &QToolButton::clicked, this, &ModernDbWorkbenchPane::openVectorWorkbench);
    connect(dynBtn, &QToolButton::clicked, this, &ModernDbWorkbenchPane::openDynamoDbQueryDialog);
    connect(hbBtn, &QToolButton::clicked, this, &ModernDbWorkbenchPane::openHBaseScannerDialog);
    connect(meiliBtn, &QToolButton::clicked, this, &ModernDbWorkbenchPane::openMeilisearchTuningDialog);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("modernDbWorkbenchTabs"));
    tabs_->addTab(buildMysqlDdlTab(), quesail::trText(QStringLiteral("MySQL 无锁 DDL 预判")));
    tabs_->addTab(buildPgMultimodalTab(), quesail::trText(QStringLiteral("PostgreSQL 多模扩展")));
    tabs_->addTab(buildMaterializedViewTab(), quesail::trText(QStringLiteral("物化视图刷新与重写")));
    tabs_->addTab(buildOracle23aiTab(), quesail::trText(QStringLiteral("Oracle 23ai 原生特性")));
    rootLayout->addWidget(tabs_, 1);

    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });

    runMysqlDdlAnalysis();
    updatePgMultimodalPreview();
    updateMaterializedViewPreview();
    updateOracle23aiPreview();
}

ModernDbWorkbenchPane::~ModernDbWorkbenchPane() = default;

QJsonObject ModernDbWorkbenchPane::sessionState() const {
    QJsonObject state;
    state.insert(QStringLiteral("pane"), QStringLiteral("modernDbWorkbench"));
    if (tabs_)
        state.insert(QStringLiteral("activeTab"), tabs_->currentIndex());
    if (mysqlVersionSelect_)
        state.insert(QStringLiteral("mysqlVersionIndex"), mysqlVersionSelect_->currentIndex());
    if (mysqlInputEditor_)
        state.insert(QStringLiteral("mysqlDdl"), mysqlInputEditor_->toPlainText());
    if (pgModeSelect_)
        state.insert(QStringLiteral("pgMode"), pgModeSelect_->currentIndex());
    if (pgSchemaEdit_)
        state.insert(QStringLiteral("pgSchema"), pgSchemaEdit_->text());
    if (pgTableEdit_)
        state.insert(QStringLiteral("pgTable"), pgTableEdit_->text());
    if (pgColumnEdit_)
        state.insert(QStringLiteral("pgColumn"), pgColumnEdit_->text());
    if (pgGisWktEdit_)
        state.insert(QStringLiteral("pgWkt"), pgGisWktEdit_->toPlainText());
    if (mvEngineSelect_)
        state.insert(QStringLiteral("mvEngine"), mvEngineSelect_->currentIndex());
    if (mvSchemaEdit_)
        state.insert(QStringLiteral("mvSchema"), mvSchemaEdit_->text());
    if (mvBaseTableEdit_)
        state.insert(QStringLiteral("mvBaseTable"), mvBaseTableEdit_->text());
    if (mvNameEdit_)
        state.insert(QStringLiteral("mvName"), mvNameEdit_->text());
    if (oraTemplateSelect_)
        state.insert(QStringLiteral("oracleTemplate"), oraTemplateSelect_->currentIndex());
    if (oraSchemaEdit_)
        state.insert(QStringLiteral("oracleSchema"), oraSchemaEdit_->text());
    return state;
}

void ModernDbWorkbenchPane::restoreView(const QJsonObject &state) {
    if (state.contains(QStringLiteral("activeTab")) && tabs_) {
        const int idx = state.value(QStringLiteral("activeTab")).toInt(0);
        if (idx >= 0 && idx < tabs_->count())
            tabs_->setCurrentIndex(idx);
    }
    if (state.contains(QStringLiteral("mysqlVersionIndex")) && mysqlVersionSelect_) {
        const int idx = state.value(QStringLiteral("mysqlVersionIndex")).toInt(1);
        if (idx >= 0 && idx < mysqlVersionSelect_->count())
            mysqlVersionSelect_->setCurrentIndex(idx);
    }
    if (state.contains(QStringLiteral("mysqlDdl")) && mysqlInputEditor_)
        mysqlInputEditor_->setPlainText(state.value(QStringLiteral("mysqlDdl")).toString());
    if (state.contains(QStringLiteral("pgMode")) && pgModeSelect_) {
        const int mode = state.value(QStringLiteral("pgMode")).toInt(0);
        if (mode >= 0 && mode < pgModeSelect_->count())
            pgModeSelect_->setCurrentIndex(mode);
    }
    if (state.contains(QStringLiteral("pgSchema")) && pgSchemaEdit_)
        pgSchemaEdit_->setText(state.value(QStringLiteral("pgSchema")).toString());
    if (state.contains(QStringLiteral("pgTable")) && pgTableEdit_)
        pgTableEdit_->setText(state.value(QStringLiteral("pgTable")).toString());
    if (state.contains(QStringLiteral("pgColumn")) && pgColumnEdit_)
        pgColumnEdit_->setText(state.value(QStringLiteral("pgColumn")).toString());
    if (state.contains(QStringLiteral("pgWkt")) && pgGisWktEdit_)
        pgGisWktEdit_->setPlainText(state.value(QStringLiteral("pgWkt")).toString());
    if (state.contains(QStringLiteral("mvEngine")) && mvEngineSelect_) {
        const int eng = state.value(QStringLiteral("mvEngine")).toInt(0);
        if (eng >= 0 && eng < mvEngineSelect_->count())
            mvEngineSelect_->setCurrentIndex(eng);
    }
    if (state.contains(QStringLiteral("mvSchema")) && mvSchemaEdit_)
        mvSchemaEdit_->setText(state.value(QStringLiteral("mvSchema")).toString());
    if (state.contains(QStringLiteral("mvBaseTable")) && mvBaseTableEdit_)
        mvBaseTableEdit_->setText(state.value(QStringLiteral("mvBaseTable")).toString());
    if (state.contains(QStringLiteral("mvName")) && mvNameEdit_)
        mvNameEdit_->setText(state.value(QStringLiteral("mvName")).toString());
    if (state.contains(QStringLiteral("oracleTemplate")) && oraTemplateSelect_) {
        const int tpl = state.value(QStringLiteral("oracleTemplate")).toInt(0);
        if (tpl >= 0 && tpl < oraTemplateSelect_->count())
            oraTemplateSelect_->setCurrentIndex(tpl);
    }
    if (state.contains(QStringLiteral("oracleSchema")) && oraSchemaEdit_)
        oraSchemaEdit_->setText(state.value(QStringLiteral("oracleSchema")).toString());

    runMysqlDdlAnalysis();
    updatePgMultimodalPreview();
    updateMaterializedViewPreview();
    updateOracle23aiPreview();
}

QWidget *ModernDbWorkbenchPane::buildMysqlDdlTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *topCard = makeCard(cardFrames_, page);
    auto *topRow = new QHBoxLayout(topCard);
    topRow->setContentsMargins(10, 8, 10, 8);
    topRow->setSpacing(8);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("目标 MySQL 版本")), topCard));
    mysqlVersionSelect_ = new Select(topCard);
    mysqlVersionSelect_->setObjectName(QStringLiteral("mysqlDdlVersionSelect"));
    mysqlVersionSelect_->addItem(quesail::trText(QStringLiteral("MySQL 8.0.12（仅尾部加列 INSTANT）")));
    mysqlVersionSelect_->addItem(quesail::trText(QStringLiteral("MySQL 8.0.29+（支持中间加列与删列 INSTANT）")));
    mysqlVersionSelect_->addItem(quesail::trText(QStringLiteral("MySQL 8.4 LTS")));
    mysqlVersionSelect_->setCurrentIndex(1);
    topRow->addWidget(mysqlVersionSelect_);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("示例模板")), topCard));
    mysqlPresetSelect_ = new Select(topCard);
    mysqlPresetSelect_->setObjectName(QStringLiteral("mysqlDdlPresetSelect"));
    mysqlPresetSelect_->addItem(quesail::trText(QStringLiteral("表尾 ADD COLUMN (INSTANT)")),
                                QStringLiteral("ALTER TABLE orders ADD COLUMN note VARCHAR(200) NULL;"));
    mysqlPresetSelect_->addItem(quesail::trText(QStringLiteral("中间 AFTER 加列（8.0.29+ INSTANT）")),
                                QStringLiteral("ALTER TABLE orders ADD COLUMN channel VARCHAR(32) AFTER user_id;"));
    mysqlPresetSelect_->addItem(quesail::trText(QStringLiteral("MODIFY COLUMN INT 转 BIGINT (COPY)")),
                                QStringLiteral("ALTER TABLE orders MODIFY COLUMN amount BIGINT NOT NULL;"));
    mysqlPresetSelect_->addItem(quesail::trText(QStringLiteral("ADD INDEX 二级索引 (INPLACE LOCK=NONE)")),
                                QStringLiteral("ALTER TABLE orders ADD INDEX idx_orders_created (created_at);"));
    mysqlPresetSelect_->addItem(quesail::trText(QStringLiteral("GENERATED STORED 列 (COPY)")),
                                QStringLiteral("ALTER TABLE orders ADD COLUMN total_cents BIGINT GENERATED ALWAYS AS (qty * price) STORED;"));
    topRow->addWidget(mysqlPresetSelect_, 1);

    mysqlAnalyzeButton_ = new Button(quesail::trText(QStringLiteral("预判分析")),
                                     QStringLiteral("mysqlDdlAnalyzeBtn"),
                                     Icon::Run,
                                     topCard);
    topRow->addWidget(mysqlAnalyzeButton_);
    layout->addWidget(topCard);

    auto *splitter = new QSplitter(Qt::Vertical, page);

    auto *inputCard = makeCard(cardFrames_, splitter);
    auto *inputLayout = new QVBoxLayout(inputCard);
    inputLayout->setContentsMargins(10, 8, 10, 8);
    inputLayout->setSpacing(6);
    inputLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("待评估 ALTER TABLE 语句")), inputCard));
    mysqlInputEditor_ = makeSqlPreviewEditor(quesail::DatabaseKind::MySQL, false, inputCard);
    mysqlInputEditor_->setObjectName(QStringLiteral("mysqlDdlInputEditor"));
    mysqlInputEditor_->setPlainText(QStringLiteral("ALTER TABLE orders ADD COLUMN note VARCHAR(200) NULL;"));
    inputLayout->addWidget(mysqlInputEditor_, 1);

    auto *impactCard = makeCard(cardFrames_, splitter);
    auto *impactLayout = new QVBoxLayout(impactCard);
    impactLayout->setContentsMargins(10, 8, 10, 8);
    impactLayout->setSpacing(6);

    auto *badgeRow = new QHBoxLayout();
    badgeRow->setSpacing(8);
    mysqlAlgoBadge_ = new QLabel(impactCard);
    mysqlAlgoBadge_->setObjectName(QStringLiteral("mysqlAlgoBadge"));
    mysqlLockBadge_ = new QLabel(impactCard);
    mysqlLockBadge_->setObjectName(QStringLiteral("mysqlLockBadge"));
    mysqlCopyBadge_ = new QLabel(impactCard);
    mysqlCopyBadge_->setObjectName(QStringLiteral("mysqlCopyBadge"));
    mysqlDmlBadge_ = new QLabel(impactCard);
    mysqlDmlBadge_->setObjectName(QStringLiteral("mysqlDmlBadge"));
    badgeRow->addWidget(mysqlAlgoBadge_);
    badgeRow->addWidget(mysqlLockBadge_);
    badgeRow->addWidget(mysqlCopyBadge_);
    badgeRow->addWidget(mysqlDmlBadge_);
    badgeRow->addStretch();
    impactLayout->addLayout(badgeRow);

    mysqlSummaryLabel_ = new QLabel(impactCard);
    mysqlSummaryLabel_->setWordWrap(true);
    QFont summaryFont = mysqlSummaryLabel_->font();
    summaryFont.setBold(true);
    mysqlSummaryLabel_->setFont(summaryFont);
    impactLayout->addWidget(mysqlSummaryLabel_);

    mysqlDetailLabel_ = new QLabel(impactCard);
    mysqlDetailLabel_->setWordWrap(true);
    impactLayout->addWidget(mysqlDetailLabel_);

    auto *suggestCard = makeCard(cardFrames_, splitter);
    auto *suggestLayout = new QVBoxLayout(suggestCard);
    suggestLayout->setContentsMargins(10, 8, 10, 8);
    suggestLayout->setSpacing(6);

    auto *suggestHeader = new QHBoxLayout();
    suggestHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("建议执行语句（附带 ALGORITHM / LOCK）")), suggestCard));
    suggestHeader->addStretch();
    auto *copyBtn = new Button(quesail::trText(QStringLiteral("复制 SQL")),
                               QStringLiteral("mysqlCopySuggestedBtn"),
                               Icon::Copy,
                               suggestCard);
    auto *sendBtn = new Button(quesail::trText(QStringLiteral("发送到查询编辑器")),
                               QStringLiteral("mysqlSendQueryBtn"),
                               Icon::Run,
                               suggestCard);
    suggestHeader->addWidget(copyBtn);
    suggestHeader->addWidget(sendBtn);
    suggestLayout->addLayout(suggestHeader);

    mysqlSuggestedEditor_ = makeSqlPreviewEditor(quesail::DatabaseKind::MySQL, true, suggestCard);
    mysqlSuggestedEditor_->setObjectName(QStringLiteral("mysqlSuggestedSqlEditor"));
    suggestLayout->addWidget(mysqlSuggestedEditor_, 1);

    splitter->addWidget(inputCard);
    splitter->addWidget(impactCard);
    splitter->addWidget(suggestCard);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 2);
    layout->addWidget(splitter, 1);

    connect(mysqlAnalyzeButton_, &QToolButton::clicked, this, &ModernDbWorkbenchPane::runMysqlDdlAnalysis);
    connect(mysqlVersionSelect_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            &ModernDbWorkbenchPane::runMysqlDdlAnalysis);
    connect(mysqlPresetSelect_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this](int idx) {
                if (idx >= 0 && mysqlPresetSelect_ && mysqlInputEditor_) {
                    const QString presetSql = mysqlPresetSelect_->itemData(idx).toString();
                    if (!presetSql.isEmpty()) {
                        mysqlInputEditor_->setPlainText(presetSql);
                        runMysqlDdlAnalysis();
                    }
                }
            });
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        copySqlToClipboard(mysqlSuggestedEditor_ ? mysqlSuggestedEditor_->toPlainText() : QString());
    });
    connect(sendBtn, &QToolButton::clicked, this, [this] {
        sendSqlToQuery(mysqlSuggestedEditor_ ? mysqlSuggestedEditor_->toPlainText() : QString());
    });

    return page;
}

QWidget *ModernDbWorkbenchPane::buildPgMultimodalTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *topCard = makeCard(cardFrames_, page);
    auto *topRow = new QHBoxLayout(topCard);
    topRow->setContentsMargins(10, 8, 10, 8);
    topRow->setSpacing(8);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("扩展模式")), topCard));
    pgModeSelect_ = new Select(topCard);
    pgModeSelect_->setObjectName(QStringLiteral("pgMultimodalModeSelect"));
    pgModeSelect_->addItem(quesail::trText(QStringLiteral("pgvector 向量检索")));
    pgModeSelect_->addItem(quesail::trText(QStringLiteral("JSONB + GIN 索引")));
    pgModeSelect_->addItem(quesail::trText(QStringLiteral("tsvector 全文检索")));
    pgModeSelect_->addItem(quesail::trText(QStringLiteral("TimescaleDB 压缩策略")));
    pgModeSelect_->addItem(quesail::trText(QStringLiteral("PostGIS 空间几何")));
    topRow->addWidget(pgModeSelect_);

    topRow->addWidget(new QLabel(QStringLiteral("Schema"), topCard));
    pgSchemaEdit_ = new TextInput(QStringLiteral("public"), topCard);
    pgSchemaEdit_->setMaximumWidth(120);
    topRow->addWidget(pgSchemaEdit_);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("表名")), topCard));
    pgTableEdit_ = new TextInput(QStringLiteral("documents"), topCard);
    pgTableEdit_->setMaximumWidth(160);
    topRow->addWidget(pgTableEdit_);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("列名")), topCard));
    pgColumnEdit_ = new TextInput(QStringLiteral("embedding"), topCard);
    pgColumnEdit_->setMaximumWidth(150);
    topRow->addWidget(pgColumnEdit_);
    topRow->addStretch();
    layout->addWidget(topCard);

    auto *splitter = new QSplitter(Qt::Vertical, page);

    auto *paramsCard = makeCard(cardFrames_, splitter);
    auto *paramsLayout = new QVBoxLayout(paramsCard);
    paramsLayout->setContentsMargins(10, 8, 10, 8);
    pgModeStack_ = new QStackedWidget(paramsCard);
    paramsLayout->addWidget(pgModeStack_);

    // Mode 0: pgvector
    {
        auto *w = new QWidget(pgModeStack_);
        auto *form = new QFormLayout(w);
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);

        pgVecIndexSelect_ = new Select(w);
        pgVecIndexSelect_->addItem(QStringLiteral("HNSW"));
        pgVecIndexSelect_->addItem(QStringLiteral("IVFFlat"));
        pgVecMetricSelect_ = new Select(w);
        pgVecMetricSelect_->addItem(QStringLiteral("L2 (<-> / vector_l2_ops)"));
        pgVecMetricSelect_->addItem(QStringLiteral("Cosine (<=> / vector_cosine_ops)"));
        pgVecMetricSelect_->addItem(QStringLiteral("InnerProduct (<#> / vector_ip_ops)"));
        pgVecMetricSelect_->setCurrentIndex(1);

        auto *indexRow = new QHBoxLayout();
        indexRow->setSpacing(8);
        indexRow->addWidget(pgVecIndexSelect_);
        indexRow->addWidget(pgVecMetricSelect_);
        pgVecMSpin_ = new NumberInput(w);
        pgVecMSpin_->setRange(2, 128);
        pgVecMSpin_->setValue(16);
        pgVecEfSpin_ = new NumberInput(w);
        pgVecEfSpin_->setRange(4, 2000);
        pgVecEfSpin_->setValue(64);
        pgVecListsSpin_ = new NumberInput(w);
        pgVecListsSpin_->setRange(1, 100000);
        pgVecListsSpin_->setValue(100);
        pgVecTopKSpin_ = new NumberInput(w);
        pgVecTopKSpin_->setRange(1, 5000);
        pgVecTopKSpin_->setValue(10);
        indexRow->addWidget(new QLabel(QStringLiteral("m:"), w));
        indexRow->addWidget(pgVecMSpin_);
        indexRow->addWidget(new QLabel(QStringLiteral("ef:"), w));
        indexRow->addWidget(pgVecEfSpin_);
        indexRow->addWidget(new QLabel(QStringLiteral("lists:"), w));
        indexRow->addWidget(pgVecListsSpin_);
        indexRow->addWidget(new QLabel(QStringLiteral("Top-K:"), w));
        indexRow->addWidget(pgVecTopKSpin_);
        form->addRow(quesail::trText(QStringLiteral("向量索引参数")), indexRow);

        pgVecSelectColsEdit_ = new TextInput(QStringLiteral("id, title"), w);
        form->addRow(quesail::trText(QStringLiteral("返回列")), pgVecSelectColsEdit_);
        pgVecLiteralEdit_ = new TextInput(QStringLiteral("[0.12, -0.34, 0.56, 0.78]"), w);
        form->addRow(quesail::trText(QStringLiteral("查询向量字面量")), pgVecLiteralEdit_);
        pgModeStack_->addWidget(w);
    }

    // Mode 1: JSONB + GIN
    {
        auto *w = new QWidget(pgModeStack_);
        auto *form = new QFormLayout(w);
        form->setContentsMargins(0, 0, 0, 0);
        pgJsonbPathOpsCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用 jsonb_path_ops 操作符类（针对 @> 包含查询体积更小更快）")), w);
        pgJsonbPathOpsCheck_->setChecked(true);
        form->addRow(quesail::trText(QStringLiteral("GIN 选项")), pgJsonbPathOpsCheck_);
        pgModeStack_->addWidget(w);
    }

    // Mode 2: tsvector FTS
    {
        auto *w = new QWidget(pgModeStack_);
        auto *form = new QFormLayout(w);
        form->setContentsMargins(0, 0, 0, 0);
        pgFtsLangEdit_ = new TextInput(QStringLiteral("simple"), w);
        pgFtsQueryEdit_ = new TextInput(QStringLiteral("postgres vector search"), w);
        form->addRow(quesail::trText(QStringLiteral("分词配置 (regconfig)")), pgFtsLangEdit_);
        form->addRow(quesail::trText(QStringLiteral("检索关键词")), pgFtsQueryEdit_);
        pgModeStack_->addWidget(w);
    }

    // Mode 3: TimescaleDB Compression
    {
        auto *w = new QWidget(pgModeStack_);
        auto *form = new QFormLayout(w);
        form->setContentsMargins(0, 0, 0, 0);
        pgTsSegmentEdit_ = new TextInput(QStringLiteral("device_id"), w);
        pgTsOrderEdit_ = new TextInput(QStringLiteral("ts DESC"), w);
        pgTsCompressEdit_ = new TextInput(QStringLiteral("7 days"), w);
        pgTsDropEdit_ = new TextInput(QStringLiteral("90 days"), w);
        form->addRow(quesail::trText(QStringLiteral("分段键 (segmentby)")), pgTsSegmentEdit_);
        form->addRow(quesail::trText(QStringLiteral("排序键 (orderby)")), pgTsOrderEdit_);
        form->addRow(quesail::trText(QStringLiteral("自动压缩周期")), pgTsCompressEdit_);
        form->addRow(quesail::trText(QStringLiteral("数据保留周期（可选）")), pgTsDropEdit_);
        pgModeStack_->addWidget(w);
    }

    // Mode 4: PostGIS + Canvas
    {
        auto *w = new QWidget(pgModeStack_);
        auto *gisLayout = new QHBoxLayout(w);
        gisLayout->setContentsMargins(0, 0, 0, 0);
        gisLayout->setSpacing(10);

        auto *leftCol = new QVBoxLayout();
        leftCol->setSpacing(6);

        auto *coordRow = new QHBoxLayout();
        coordRow->setSpacing(6);
        pgGisLonSpin_ = new DecimalInput(w);
        pgGisLonSpin_->setRange(-180.0, 180.0);
        pgGisLonSpin_->setDecimals(6);
        pgGisLonSpin_->setValue(121.473701);
        pgGisLatSpin_ = new DecimalInput(w);
        pgGisLatSpin_->setRange(-90.0, 90.0);
        pgGisLatSpin_->setDecimals(6);
        pgGisLatSpin_->setValue(31.230416);
        pgGisSridSpin_ = new NumberInput(w);
        pgGisSridSpin_->setRange(1, 999999);
        pgGisSridSpin_->setValue(4326);
        pgGisLimitSpin_ = new NumberInput(w);
        pgGisLimitSpin_->setRange(1, 5000);
        pgGisLimitSpin_->setValue(50);
        coordRow->addWidget(new QLabel(QStringLiteral("Lon:"), w));
        coordRow->addWidget(pgGisLonSpin_);
        coordRow->addWidget(new QLabel(QStringLiteral("Lat:"), w));
        coordRow->addWidget(pgGisLatSpin_);
        coordRow->addWidget(new QLabel(QStringLiteral("SRID:"), w));
        coordRow->addWidget(pgGisSridSpin_);
        coordRow->addWidget(new QLabel(QStringLiteral("Limit:"), w));
        coordRow->addWidget(pgGisLimitSpin_);
        leftCol->addLayout(coordRow);

        auto *wktHeaderRow = new QHBoxLayout();
        wktHeaderRow->addWidget(new QLabel(quesail::trText(QStringLiteral("WKT / EWKT 几何预览")), w));
        pgGisPresetSelect_ = new Select(w);
        pgGisPresetSelect_->addItem(QStringLiteral("POLYGON"),
                                    QStringLiteral("SRID=4326;POLYGON((121.40 31.20, 121.52 31.20, 121.55 31.28, 121.44 31.30, 121.40 31.20))"));
        pgGisPresetSelect_->addItem(QStringLiteral("MULTIPOLYGON"),
                                    QStringLiteral("MULTIPOLYGON(((0 0, 4 0, 4 3, 0 3, 0 0)), ((5 1, 8 1, 8 4, 5 4, 5 1)))"));
        pgGisPresetSelect_->addItem(QStringLiteral("LINESTRING"),
                                    QStringLiteral("LINESTRING(121.40 31.20, 121.45 31.24, 121.52 31.26)"));
        pgGisPresetSelect_->addItem(QStringLiteral("POINT"),
                                    QStringLiteral("SRID=4326;POINT(121.473701 31.230416)"));
        wktHeaderRow->addWidget(pgGisPresetSelect_);
        leftCol->addLayout(wktHeaderRow);

        pgGisWktEdit_ = new MultiLineInput(w);
        pgGisWktEdit_->setObjectName(QStringLiteral("pgGisWktEdit"));
        pgGisWktEdit_->setMaximumHeight(95);
        pgGisWktEdit_->setPlainText(
            QStringLiteral("SRID=4326;POLYGON((121.40 31.20, 121.52 31.20, 121.55 31.28, 121.44 31.30, 121.40 31.20))"));
        leftCol->addWidget(pgGisWktEdit_, 1);

        pgGisStatusLabel_ = new QLabel(w);
        pgGisStatusLabel_->setWordWrap(true);
        leftCol->addWidget(pgGisStatusLabel_);

        postGisCanvas_ = new PostGisCanvasWidget(w);
        gisLayout->addLayout(leftCol, 1);
        gisLayout->addWidget(postGisCanvas_, 1);
        pgModeStack_->addWidget(w);
    }

    auto *previewCard = makeCard(cardFrames_, splitter);
    auto *previewLayout = new QVBoxLayout(previewCard);
    previewLayout->setContentsMargins(10, 8, 10, 8);
    previewLayout->setSpacing(6);

    auto *previewHeader = new QHBoxLayout();
    previewHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("生成的 PostgreSQL 多模 SQL")), previewCard));
    previewHeader->addStretch();
    auto *copyBtn = new Button(quesail::trText(QStringLiteral("复制 SQL")),
                               QStringLiteral("pgCopySqlBtn"),
                               Icon::Copy,
                               previewCard);
    auto *sendBtn = new Button(quesail::trText(QStringLiteral("发送到查询编辑器")),
                               QStringLiteral("pgSendQueryBtn"),
                               Icon::Run,
                               previewCard);
    previewHeader->addWidget(copyBtn);
    previewHeader->addWidget(sendBtn);
    previewLayout->addLayout(previewHeader);

    pgPreviewEditor_ = makeSqlPreviewEditor(quesail::DatabaseKind::PostgreSQL, true, previewCard);
    pgPreviewEditor_->setObjectName(QStringLiteral("pgMultimodalPreviewEditor"));
    previewLayout->addWidget(pgPreviewEditor_, 1);

    splitter->addWidget(paramsCard);
    splitter->addWidget(previewCard);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    connect(pgModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (pgModeStack_)
            pgModeStack_->setCurrentIndex(idx);
        if (pgColumnEdit_) {
            const QString cur = pgColumnEdit_->text().trimmed();
            if (idx == kPgModeVector && (cur.isEmpty() || cur == QLatin1String("payload") || cur == QLatin1String("content") || cur == QLatin1String("geom")))
                pgColumnEdit_->setText(QStringLiteral("embedding"));
            else if (idx == kPgModeJsonb && (cur.isEmpty() || cur == QLatin1String("embedding") || cur == QLatin1String("content") || cur == QLatin1String("geom")))
                pgColumnEdit_->setText(QStringLiteral("payload"));
            else if (idx == kPgModeFts && (cur.isEmpty() || cur == QLatin1String("embedding") || cur == QLatin1String("payload") || cur == QLatin1String("geom")))
                pgColumnEdit_->setText(QStringLiteral("content"));
            else if (idx == kPgModePostGis && (cur.isEmpty() || cur == QLatin1String("embedding") || cur == QLatin1String("payload") || cur == QLatin1String("content")))
                pgColumnEdit_->setText(QStringLiteral("geom"));
        }
        updatePgMultimodalPreview();
    });

    for (auto *edit : {pgSchemaEdit_, pgTableEdit_, pgColumnEdit_, pgVecSelectColsEdit_, pgVecLiteralEdit_,
                       pgFtsLangEdit_, pgFtsQueryEdit_, pgTsSegmentEdit_, pgTsOrderEdit_, pgTsCompressEdit_, pgTsDropEdit_}) {
        connect(edit, &QLineEdit::textChanged, this, &ModernDbWorkbenchPane::updatePgMultimodalPreview);
    }
    for (auto *combo : {pgVecIndexSelect_, pgVecMetricSelect_})
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ModernDbWorkbenchPane::updatePgMultimodalPreview);
    for (auto *spin : {pgVecMSpin_, pgVecEfSpin_, pgVecListsSpin_, pgVecTopKSpin_, pgGisSridSpin_, pgGisLimitSpin_})
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, &ModernDbWorkbenchPane::updatePgMultimodalPreview);
    for (auto *dspin : {pgGisLonSpin_, pgGisLatSpin_})
        connect(dspin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &ModernDbWorkbenchPane::updatePgMultimodalPreview);
    connect(pgJsonbPathOpsCheck_, &QCheckBox::toggled, this, &ModernDbWorkbenchPane::updatePgMultimodalPreview);
    connect(pgGisWktEdit_, &QPlainTextEdit::textChanged, this, &ModernDbWorkbenchPane::updatePgMultimodalPreview);
    connect(pgGisPresetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0 && pgGisPresetSelect_ && pgGisWktEdit_) {
            const QString wkt = pgGisPresetSelect_->itemData(idx).toString();
            if (!wkt.isEmpty())
                pgGisWktEdit_->setPlainText(wkt);
        }
    });
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        copySqlToClipboard(pgPreviewEditor_ ? pgPreviewEditor_->toPlainText() : QString());
    });
    connect(sendBtn, &QToolButton::clicked, this, [this] {
        sendSqlToQuery(pgPreviewEditor_ ? pgPreviewEditor_->toPlainText() : QString());
    });

    return page;
}

QWidget *ModernDbWorkbenchPane::buildMaterializedViewTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *formCard = makeCard(cardFrames_, page);
    auto *formLayout = new QFormLayout(formCard);
    formLayout->setContentsMargins(10, 8, 10, 8);
    formLayout->setSpacing(6);

    mvEngineSelect_ = new Select(formCard);
    mvEngineSelect_->setObjectName(QStringLiteral("mvEngineSelect"));
    mvEngineSelect_->addItem(QStringLiteral("PostgreSQL"));
    mvEngineSelect_->addItem(QStringLiteral("Oracle"));
    mvEngineSelect_->addItem(quesail::trText(QStringLiteral("达梦 DM8")));
    formLayout->addRow(quesail::trText(QStringLiteral("目标数据库引擎")), mvEngineSelect_);

    mvSchemaEdit_ = new TextInput(QStringLiteral("analytics"), formCard);
    mvBaseTableEdit_ = new TextInput(QStringLiteral("orders"), formCard);
    mvNameEdit_ = new TextInput(QStringLiteral("mv_daily_sales"), formCard);
    formLayout->addRow(QStringLiteral("Schema"), mvSchemaEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("基表名称")), mvBaseTableEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("物化视图名称")), mvNameEdit_);

    auto *optsRow = new QHBoxLayout();
    optsRow->setSpacing(12);
    mvPgConcurrentlyCheck_ = new CheckBox(QStringLiteral("CONCURRENTLY (PostgreSQL)"), formCard);
    mvPgConcurrentlyCheck_->setChecked(true);
    mvOracleRowIdCheck_ = new CheckBox(QStringLiteral("WITH ROWID (Oracle)"), formCard);
    mvOracleRowIdCheck_->setChecked(true);
    mvOracleNewValuesCheck_ = new CheckBox(QStringLiteral("INCLUDING NEW VALUES (Oracle)"), formCard);
    mvOracleNewValuesCheck_->setChecked(true);
    mvOracleRewriteCheck_ = new CheckBox(QStringLiteral("ENABLE QUERY REWRITE (Oracle)"), formCard);
    mvOracleRewriteCheck_->setChecked(true);
    optsRow->addWidget(mvPgConcurrentlyCheck_);
    optsRow->addWidget(mvOracleRowIdCheck_);
    optsRow->addWidget(mvOracleNewValuesCheck_);
    optsRow->addWidget(mvOracleRewriteCheck_);
    optsRow->addStretch();
    formLayout->addRow(quesail::trText(QStringLiteral("刷新与重写选项")), optsRow);
    layout->addWidget(formCard);

    auto *previewCard = makeCard(cardFrames_, page);
    auto *previewLayout = new QVBoxLayout(previewCard);
    previewLayout->setContentsMargins(10, 8, 10, 8);
    previewLayout->setSpacing(6);

    auto *headerRow = new QHBoxLayout();
    headerRow->addWidget(new QLabel(quesail::trText(QStringLiteral("诊断查询与刷新 / 重写脚本")), previewCard));
    headerRow->addStretch();
    auto *copyBtn = new Button(quesail::trText(QStringLiteral("复制 SQL")),
                               QStringLiteral("mvCopySqlBtn"),
                               Icon::Copy,
                               previewCard);
    auto *sendBtn = new Button(quesail::trText(QStringLiteral("发送到查询编辑器")),
                               QStringLiteral("mvSendQueryBtn"),
                               Icon::Run,
                               previewCard);
    headerRow->addWidget(copyBtn);
    headerRow->addWidget(sendBtn);
    previewLayout->addLayout(headerRow);

    mvPreviewEditor_ = makeSqlPreviewEditor(quesail::DatabaseKind::PostgreSQL, true, previewCard);
    mvPreviewEditor_->setObjectName(QStringLiteral("mvPreviewEditor"));
    previewLayout->addWidget(mvPreviewEditor_, 1);
    layout->addWidget(previewCard, 1);

    connect(mvEngineSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ModernDbWorkbenchPane::updateMaterializedViewPreview);
    for (auto *edit : {mvSchemaEdit_, mvBaseTableEdit_, mvNameEdit_})
        connect(edit, &QLineEdit::textChanged, this, &ModernDbWorkbenchPane::updateMaterializedViewPreview);
    for (auto *chk : {mvPgConcurrentlyCheck_, mvOracleRowIdCheck_, mvOracleNewValuesCheck_, mvOracleRewriteCheck_})
        connect(chk, &QCheckBox::toggled, this, &ModernDbWorkbenchPane::updateMaterializedViewPreview);
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        copySqlToClipboard(mvPreviewEditor_ ? mvPreviewEditor_->toPlainText() : QString());
    });
    connect(sendBtn, &QToolButton::clicked, this, [this] {
        sendSqlToQuery(mvPreviewEditor_ ? mvPreviewEditor_->toPlainText() : QString());
    });

    return page;
}

QWidget *ModernDbWorkbenchPane::buildOracle23aiTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *formCard = makeCard(cardFrames_, page);
    auto *formLayout = new QFormLayout(formCard);
    formLayout->setContentsMargins(10, 8, 10, 8);
    formLayout->setSpacing(6);

    oraTemplateSelect_ = new Select(formCard);
    oraTemplateSelect_->setObjectName(QStringLiteral("oracle23aiTemplateSelect"));
    oraTemplateSelect_->addItem(quesail::trText(QStringLiteral("VECTOR 向量索引 (AI Vector Search)")));
    oraTemplateSelect_->addItem(quesail::trText(QStringLiteral("JSON 关系二元性视图 (Duality View)")));
    oraTemplateSelect_->addItem(quesail::trText(QStringLiteral("SQL/PGQ 属性图查询 (Property Graph)")));
    formLayout->addRow(quesail::trText(QStringLiteral("Oracle 23ai 特性模板")), oraTemplateSelect_);

    oraSchemaEdit_ = new TextInput(QStringLiteral("APP"), formCard);
    oraPrimaryNameEdit_ = new TextInput(QStringLiteral("DOC_CHUNKS"), formCard);
    oraSecondaryNameEdit_ = new TextInput(QStringLiteral("EMBEDDING"), formCard);
    oraTertiaryNameEdit_ = new TextInput(QStringLiteral("d"), formCard);
    oraAccuracySpin_ = new NumberInput(formCard);
    oraAccuracySpin_->setRange(1, 100);
    oraAccuracySpin_->setValue(95);

    oraPrimaryLabel_ = new QLabel(quesail::trText(QStringLiteral("表名")), formCard);
    oraSecondaryLabel_ = new QLabel(quesail::trText(QStringLiteral("向量列名")), formCard);
    oraTertiaryLabel_ = new QLabel(quesail::trText(QStringLiteral("别名 / 边表")), formCard);
    oraAccuracyLabel_ = new QLabel(quesail::trText(QStringLiteral("目标精度 (%)")), formCard);

    formLayout->addRow(QStringLiteral("Schema"), oraSchemaEdit_);
    formLayout->addRow(oraPrimaryLabel_, oraPrimaryNameEdit_);
    formLayout->addRow(oraSecondaryLabel_, oraSecondaryNameEdit_);
    formLayout->addRow(oraTertiaryLabel_, oraTertiaryNameEdit_);
    formLayout->addRow(oraAccuracyLabel_, oraAccuracySpin_);
    layout->addWidget(formCard);

    auto *previewCard = makeCard(cardFrames_, page);
    auto *previewLayout = new QVBoxLayout(previewCard);
    previewLayout->setContentsMargins(10, 8, 10, 8);
    previewLayout->setSpacing(6);

    auto *headerRow = new QHBoxLayout();
    headerRow->addWidget(new QLabel(quesail::trText(QStringLiteral("Oracle 23ai DDL / 查询模板")), previewCard));
    headerRow->addStretch();
    auto *copyBtn = new Button(quesail::trText(QStringLiteral("复制 SQL")),
                               QStringLiteral("oracle23CopySqlBtn"),
                               Icon::Copy,
                               previewCard);
    auto *sendBtn = new Button(quesail::trText(QStringLiteral("发送到查询编辑器")),
                               QStringLiteral("oracle23SendQueryBtn"),
                               Icon::Run,
                               previewCard);
    headerRow->addWidget(copyBtn);
    headerRow->addWidget(sendBtn);
    previewLayout->addLayout(headerRow);

    oraPreviewEditor_ = makeSqlPreviewEditor(quesail::DatabaseKind::Oracle, true, previewCard);
    oraPreviewEditor_->setObjectName(QStringLiteral("oracle23aiPreviewEditor"));
    previewLayout->addWidget(oraPreviewEditor_, 1);
    layout->addWidget(previewCard, 1);

    connect(oraTemplateSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx == kOraTemplateVector) {
            oraPrimaryLabel_->setText(quesail::trText(QStringLiteral("表名")));
            oraSecondaryLabel_->setText(quesail::trText(QStringLiteral("向量列名")));
            oraPrimaryNameEdit_->setText(QStringLiteral("DOC_CHUNKS"));
            oraSecondaryNameEdit_->setText(QStringLiteral("EMBEDDING"));
            oraTertiaryLabel_->setVisible(false);
            oraTertiaryNameEdit_->setVisible(false);
            oraAccuracyLabel_->setVisible(true);
            oraAccuracySpin_->setVisible(true);
        } else if (idx == kOraTemplateJsonDuality) {
            oraPrimaryLabel_->setText(quesail::trText(QStringLiteral("二元性视图名")));
            oraSecondaryLabel_->setText(quesail::trText(QStringLiteral("根表名称")));
            oraTertiaryLabel_->setText(quesail::trText(QStringLiteral("根表别名")));
            oraPrimaryNameEdit_->setText(QStringLiteral("ORDERS_DV"));
            oraSecondaryNameEdit_->setText(QStringLiteral("ORDERS"));
            oraTertiaryNameEdit_->setText(QStringLiteral("o"));
            oraTertiaryLabel_->setVisible(true);
            oraTertiaryNameEdit_->setVisible(true);
            oraAccuracyLabel_->setVisible(false);
            oraAccuracySpin_->setVisible(false);
        } else {
            oraPrimaryLabel_->setText(quesail::trText(QStringLiteral("属性图名称")));
            oraSecondaryLabel_->setText(quesail::trText(QStringLiteral("顶点表")));
            oraTertiaryLabel_->setText(quesail::trText(QStringLiteral("边表")));
            oraPrimaryNameEdit_->setText(QStringLiteral("ACCOUNT_GRAPH"));
            oraSecondaryNameEdit_->setText(QStringLiteral("ACCOUNTS"));
            oraTertiaryNameEdit_->setText(QStringLiteral("TRANSFERS"));
            oraTertiaryLabel_->setVisible(true);
            oraTertiaryNameEdit_->setVisible(true);
            oraAccuracyLabel_->setVisible(false);
            oraAccuracySpin_->setVisible(false);
        }
        updateOracle23aiPreview();
    });

    // Trigger initial visibility for kOraTemplateVector
    oraTertiaryLabel_->setVisible(false);
    oraTertiaryNameEdit_->setVisible(false);

    for (auto *edit : {oraSchemaEdit_, oraPrimaryNameEdit_, oraSecondaryNameEdit_, oraTertiaryNameEdit_})
        connect(edit, &QLineEdit::textChanged, this, &ModernDbWorkbenchPane::updateOracle23aiPreview);
    connect(oraAccuracySpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &ModernDbWorkbenchPane::updateOracle23aiPreview);
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        copySqlToClipboard(oraPreviewEditor_ ? oraPreviewEditor_->toPlainText() : QString());
    });
    connect(sendBtn, &QToolButton::clicked, this, [this] {
        sendSqlToQuery(oraPreviewEditor_ ? oraPreviewEditor_->toPlainText() : QString());
    });

    return page;
}

void ModernDbWorkbenchPane::runMysqlDdlAnalysis() {
    int major = 8;
    int minor = 0;
    int patch = 36;
    const int verIdx = mysqlVersionSelect_ ? mysqlVersionSelect_->currentIndex() : 1;
    if (verIdx == 0) {
        major = 8;
        minor = 0;
        patch = 12;
    } else if (verIdx == 1) {
        major = 8;
        minor = 0;
        patch = 29;
    } else {
        major = 8;
        minor = 4;
        patch = 0;
    }

    const QString sql = mysqlInputEditor_ ? mysqlInputEditor_->toPlainText() : QString();
    lastMysqlImpact_ = quesail::analyzeMysqlDdlLockImpact(sql, major, minor, patch);

    if (mysqlAlgoBadge_)
        mysqlAlgoBadge_->setText(mysqlAlgorithmText(lastMysqlImpact_.algorithm));
    if (mysqlLockBadge_)
        mysqlLockBadge_->setText(mysqlLockText(lastMysqlImpact_.lockLevel));
    if (mysqlCopyBadge_) {
        mysqlCopyBadge_->setText(lastMysqlImpact_.triggersFullTableCopy
                                     ? quesail::trText(QStringLiteral("全表拷贝/重建：是"))
                                     : quesail::trText(QStringLiteral("全表拷贝/重建：否")));
    }
    if (mysqlDmlBadge_) {
        mysqlDmlBadge_->setText(lastMysqlImpact_.blocksDml
                                    ? quesail::trText(QStringLiteral("阻塞 DML：是"))
                                    : quesail::trText(QStringLiteral("阻塞 DML：否")));
    }
    if (mysqlSummaryLabel_)
        mysqlSummaryLabel_->setText(lastMysqlImpact_.summary);
    if (mysqlDetailLabel_)
        mysqlDetailLabel_->setText(lastMysqlImpact_.detail);
    if (mysqlSuggestedEditor_)
        mysqlSuggestedEditor_->setPlainText(lastMysqlImpact_.suggestedSql);

    applyThemeStyles();
}

void ModernDbWorkbenchPane::updatePgMultimodalPreview() {
    if (!pgModeSelect_ || !pgPreviewEditor_)
        return;

    const int mode = pgModeSelect_->currentIndex();
    const QString schema = pgSchemaEdit_ ? pgSchemaEdit_->text().trimmed() : QStringLiteral("public");
    const QString table = pgTableEdit_ ? pgTableEdit_->text().trimmed() : QStringLiteral("documents");
    const QString col = pgColumnEdit_ ? pgColumnEdit_->text().trimmed() : QStringLiteral("embedding");

    QString sql;
    if (mode == kPgModeVector) {
        const auto indexKind = (pgVecIndexSelect_ && pgVecIndexSelect_->currentIndex() == 1)
            ? quesail::PgVectorIndexKind::IvfFlat
            : quesail::PgVectorIndexKind::Hnsw;
        quesail::PgVectorMetric metric = quesail::PgVectorMetric::Cosine;
        if (pgVecMetricSelect_) {
            const int mIdx = pgVecMetricSelect_->currentIndex();
            if (mIdx == 0)
                metric = quesail::PgVectorMetric::L2;
            else if (mIdx == 2)
                metric = quesail::PgVectorMetric::InnerProduct;
        }
        const QString idxSql = quesail::buildPgVectorIndexSql(
            schema,
            table,
            col,
            indexKind,
            metric,
            pgVecMSpin_ ? pgVecMSpin_->value() : 16,
            pgVecEfSpin_ ? pgVecEfSpin_->value() : 64,
            pgVecListsSpin_ ? pgVecListsSpin_->value() : 100);
        const QString querySql = quesail::buildPgVectorTopKQuerySql(
            schema,
            table,
            col,
            pgVecSelectColsEdit_ ? pgVecSelectColsEdit_->text() : QStringLiteral("*"),
            pgVecLiteralEdit_ ? pgVecLiteralEdit_->text() : QString(),
            metric,
            pgVecTopKSpin_ ? pgVecTopKSpin_->value() : 10);
        sql = idxSql + QStringLiteral("\n\n") + querySql;
    } else if (mode == kPgModeJsonb) {
        const bool pathOps = pgJsonbPathOpsCheck_ ? pgJsonbPathOpsCheck_->isChecked() : true;
        sql = quesail::buildPgJsonbGinIndexSql(schema, table, col, pathOps);
    } else if (mode == kPgModeFts) {
        sql = quesail::buildPgTsvectorFtsSql(
            schema,
            table,
            col,
            pgFtsLangEdit_ ? pgFtsLangEdit_->text() : QStringLiteral("simple"),
            pgFtsQueryEdit_ ? pgFtsQueryEdit_->text() : QString());
    } else if (mode == kPgModeTimescale) {
        sql = quesail::buildTimescaleCompressionPolicySql(
            schema,
            table,
            pgTsSegmentEdit_ ? pgTsSegmentEdit_->text() : QString(),
            pgTsOrderEdit_ ? pgTsOrderEdit_->text() : QString(),
            pgTsCompressEdit_ ? pgTsCompressEdit_->text() : QStringLiteral("7 days"),
            pgTsDropEdit_ ? pgTsDropEdit_->text() : QString());
    } else {
        sql = quesail::buildPostGisProximityQuerySql(
            schema,
            table,
            col,
            pgGisLonSpin_ ? pgGisLonSpin_->value() : 121.473701,
            pgGisLatSpin_ ? pgGisLatSpin_->value() : 31.230416,
            pgGisSridSpin_ ? pgGisSridSpin_->value() : 4326,
            pgGisLimitSpin_ ? pgGisLimitSpin_->value() : 50);

        const QString wkt = pgGisWktEdit_ ? pgGisWktEdit_->toPlainText() : QString();
        const quesail::ParsedWktGeometry parsed = quesail::parseWktGeometry(wkt);
        if (postGisCanvas_)
            postGisCanvas_->setGeometry(parsed);
        if (pgGisStatusLabel_) {
            if (parsed.valid) {
                pgGisStatusLabel_->setText(
                    quesail::trText(QStringLiteral("已解析 %1（%2 组图形），范围 X[%3, %4] Y[%5, %6]"))
                        .arg(parsed.typeName)
                        .arg(parsed.shapes.size())
                        .arg(QString::number(parsed.minX, 'f', 3),
                             QString::number(parsed.maxX, 'f', 3),
                             QString::number(parsed.minY, 'f', 3),
                             QString::number(parsed.maxY, 'f', 3)));
            } else {
                pgGisStatusLabel_->setText(parsed.error);
            }
        }
    }

    pgPreviewEditor_->setPlainText(sql);
}

void ModernDbWorkbenchPane::updateMaterializedViewPreview() {
    if (!mvEngineSelect_ || !mvPreviewEditor_)
        return;

    const int engineIdx = mvEngineSelect_->currentIndex();
    const QString schema = mvSchemaEdit_ ? mvSchemaEdit_->text().trimmed() : QString();
    const QString baseTable = mvBaseTableEdit_ ? mvBaseTableEdit_->text().trimmed() : QStringLiteral("orders");
    const QString mvName = mvNameEdit_ ? mvNameEdit_->text().trimmed() : QStringLiteral("mv_daily_sales");

    const bool isPg = engineIdx == kMvEnginePostgres;
    const bool isOracle = engineIdx == kMvEngineOracle;
    if (mvPgConcurrentlyCheck_)
        mvPgConcurrentlyCheck_->setEnabled(isPg);
    if (mvOracleRowIdCheck_)
        mvOracleRowIdCheck_->setEnabled(isOracle);
    if (mvOracleNewValuesCheck_)
        mvOracleNewValuesCheck_->setEnabled(isOracle);
    if (mvOracleRewriteCheck_)
        mvOracleRewriteCheck_->setEnabled(isOracle);

    quesail::DatabaseKind kind = quesail::DatabaseKind::PostgreSQL;
    if (engineIdx == kMvEngineOracle)
        kind = quesail::DatabaseKind::Oracle;
    else if (engineIdx == kMvEngineDameng)
        kind = quesail::DatabaseKind::Dameng;

    mvPreviewEditor_->setDiagnosticContext(kind);

    const QString diagSql = quesail::buildMaterializedViewDiagnosticSql(kind, schema, mvName);
    QStringList sections;
    sections << QStringLiteral("-- %1\n%2")
                    .arg(quesail::trText(QStringLiteral("1. 物化视图状态诊断查询")), diagSql);

    if (isPg) {
        const bool concurrently = mvPgConcurrentlyCheck_ ? mvPgConcurrentlyCheck_->isChecked() : true;
        const QString refreshSql = quesail::buildPostgresRefreshMaterializedViewSql(
            schema.isEmpty() ? QStringLiteral("public") : schema,
            mvName.isEmpty() ? QStringLiteral("mv_daily_sales") : mvName,
            concurrently,
            true);
        const QString idxSql = quesail::buildPostgresMaterializedViewIndexesSql(
            schema.isEmpty() ? QStringLiteral("public") : schema,
            mvName.isEmpty() ? QStringLiteral("mv_daily_sales") : mvName);
        sections << QStringLiteral("-- %1\n%2;")
                        .arg(quesail::trText(QStringLiteral("2. 刷新物化视图（CONCURRENTLY 需存在唯一索引）")), refreshSql);
        sections << QStringLiteral("-- %1\n%2;")
                        .arg(quesail::trText(QStringLiteral("3. 检查物化视图现有索引")), idxSql);
    } else if (isOracle) {
        const QString logSql = quesail::buildOracleMvLogSql(
            schema,
            baseTable,
            mvOracleRowIdCheck_ ? mvOracleRowIdCheck_->isChecked() : true,
            mvOracleNewValuesCheck_ ? mvOracleNewValuesCheck_->isChecked() : true);
        const QString fastSql = quesail::buildOracleMvFastRefreshSql(
            schema,
            mvName,
            mvOracleRewriteCheck_ ? mvOracleRewriteCheck_->isChecked() : true);
        sections << QStringLiteral("-- %1\n%2")
                        .arg(quesail::trText(QStringLiteral("2. 基表物化视图日志 (MV Log)")), logSql);
        sections << QStringLiteral("-- %1\n%2")
                        .arg(quesail::trText(QStringLiteral("3. 开启快速刷新与查询重写 (Query Rewrite)")), fastSql);
    } else {
        const QString cleanMv = mvName.isEmpty() ? QStringLiteral("MV_DAILY_SALES") : mvName;
        const QString qMv = quesail::quoteIdentifier(cleanMv, quesail::DatabaseKind::Dameng);
        const QString qualified = schema.isEmpty()
            ? qMv
            : quesail::quoteIdentifier(schema, quesail::DatabaseKind::Dameng) + QLatin1Char('.') + qMv;
        sections << QStringLiteral("-- %1\nREFRESH MATERIALIZED VIEW %2;")
                        .arg(quesail::trText(QStringLiteral("2. 达梦 DM8 刷新物化视图")), qualified);
    }

    mvPreviewEditor_->setPlainText(sections.join(QStringLiteral("\n\n")));
}

void ModernDbWorkbenchPane::updateOracle23aiPreview() {
    if (!oraTemplateSelect_ || !oraPreviewEditor_)
        return;

    const int tpl = oraTemplateSelect_->currentIndex();
    const QString schema = oraSchemaEdit_ ? oraSchemaEdit_->text().trimmed() : QStringLiteral("APP");
    const QString primary = oraPrimaryNameEdit_ ? oraPrimaryNameEdit_->text().trimmed() : QString();
    const QString secondary = oraSecondaryNameEdit_ ? oraSecondaryNameEdit_->text().trimmed() : QString();
    const QString tertiary = oraTertiaryNameEdit_ ? oraTertiaryNameEdit_->text().trimmed() : QString();

    QString sql;
    if (tpl == kOraTemplateVector) {
        sql = quesail::buildOracle23VectorIndexSql(
            schema,
            primary.isEmpty() ? QStringLiteral("DOC_CHUNKS") : primary,
            secondary.isEmpty() ? QStringLiteral("EMBEDDING") : secondary,
            oraAccuracySpin_ ? oraAccuracySpin_->value() : 95);
    } else if (tpl == kOraTemplateJsonDuality) {
        sql = quesail::buildOracle23JsonDualityViewSql(
            schema,
            primary.isEmpty() ? QStringLiteral("ORDERS_DV") : primary,
            secondary.isEmpty() ? QStringLiteral("ORDERS") : secondary,
            tertiary.isEmpty() ? QStringLiteral("o") : tertiary);
    } else {
        sql = quesail::buildOracle23PropertyGraphSql(
            schema,
            primary.isEmpty() ? QStringLiteral("ACCOUNT_GRAPH") : primary,
            secondary.isEmpty() ? QStringLiteral("ACCOUNTS") : secondary,
            tertiary.isEmpty() ? QStringLiteral("TRANSFERS") : tertiary);
    }
    oraPreviewEditor_->setPlainText(sql);
}

void ModernDbWorkbenchPane::applyBadgeColors(QLabel *label,
                                            const QString &bg,
                                            const QString &fg,
                                            const QString &border) {
    if (!label)
        return;
    label->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                       "border-radius:9px; padding:2px 9px; font-size:11px; font-weight:600; }")
            .arg(bg, fg, border));
}

void ModernDbWorkbenchPane::applyThemeStyles() {
    for (QFrame *card : cardFrames_)
        quesail::ui::styleCardPanel(card);

    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;

    if (mysqlAlgoBadge_) {
        switch (lastMysqlImpact_.algorithm) {
        case quesail::MysqlDdlAlgorithm::Instant:
            applyBadgeColors(mysqlAlgoBadge_, c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
            break;
        case quesail::MysqlDdlAlgorithm::Inplace:
            applyBadgeColors(mysqlAlgoBadge_, c.badgeTestBg, c.badgeTestFg, c.badgeTestFg);
            break;
        case quesail::MysqlDdlAlgorithm::Copy:
            applyBadgeColors(mysqlAlgoBadge_, c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
            break;
        case quesail::MysqlDdlAlgorithm::Unknown:
            applyBadgeColors(mysqlAlgoBadge_, c.bgSubtle, c.textSecondary, c.border);
            break;
        }
    }

    if (mysqlLockBadge_) {
        switch (lastMysqlImpact_.lockLevel) {
        case quesail::MysqlDdlLockLevel::None:
            applyBadgeColors(mysqlLockBadge_, c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
            break;
        case quesail::MysqlDdlLockLevel::Shared:
        case quesail::MysqlDdlLockLevel::Exclusive:
            applyBadgeColors(mysqlLockBadge_, c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
            break;
        case quesail::MysqlDdlLockLevel::Default:
            applyBadgeColors(mysqlLockBadge_, c.bgSubtle, c.textSecondary, c.border);
            break;
        }
    }

    if (mysqlCopyBadge_) {
        if (lastMysqlImpact_.triggersFullTableCopy)
            applyBadgeColors(mysqlCopyBadge_, c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
        else
            applyBadgeColors(mysqlCopyBadge_, c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    }

    if (mysqlDmlBadge_) {
        if (lastMysqlImpact_.blocksDml)
            applyBadgeColors(mysqlDmlBadge_, c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
        else
            applyBadgeColors(mysqlDmlBadge_, c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    }

    for (SqlEditor *editor : {mysqlInputEditor_, mysqlSuggestedEditor_, pgPreviewEditor_, mvPreviewEditor_, oraPreviewEditor_}) {
        if (editor)
            editor->refreshTheme();
    }
    if (postGisCanvas_)
        postGisCanvas_->refreshTheme();
}

void ModernDbWorkbenchPane::sendSqlToQuery(const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return;
    if (openQuery_)
        openQuery_(trimmed);
}

void ModernDbWorkbenchPane::copySqlToClipboard(const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return;
    if (auto *cb = QApplication::clipboard())
        cb->setText(trimmed);
}

void ModernDbWorkbenchPane::openVectorWorkbench() {
    auto *dlg = new VectorWorkbenchDialog(
        quesail::DatabaseKind::Qdrant,
        QString(),
        [this](const QString &cmd) { sendSqlToQuery(cmd); },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void ModernDbWorkbenchPane::openDynamoDbQueryDialog() {
    auto *dlg = new DynamoDbQueryDialog(
        QString(),
        [this](const QString &cmd) { sendSqlToQuery(cmd); },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void ModernDbWorkbenchPane::openHBaseScannerDialog() {
    auto *dlg = new HBaseScannerDialog(
        QString(),
        [this](const QString &cmd) { sendSqlToQuery(cmd); },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void ModernDbWorkbenchPane::openMeilisearchTuningDialog() {
    auto *dlg = new MeilisearchTuningDialog(
        QString(),
        [this](const QString &json) { sendSqlToQuery(json); },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}
