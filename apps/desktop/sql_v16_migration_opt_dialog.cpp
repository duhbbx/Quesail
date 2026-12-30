// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sql_v16_migration_opt_dialog.hpp"
#include "components.hpp"
#include "editor_lsp_session.hpp"
#include "select.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

void populateDialectCombo(QComboBox *combo, sql::compiler::Dialect selected) {
    const QStringList names = {
        QStringLiteral("postgresql"),
        QStringLiteral("mysql"),
        QStringLiteral("oracle"),
        QStringLiteral("sqlserver"),
        QStringLiteral("sqlite")
    };
    int curIndex = 0;
    for (int i = 0; i < names.size(); ++i) {
        combo->addItem(names[i], names[i]);
        if (names[i] == QString::fromLatin1(sql::compiler::dialectName(selected))) {
            curIndex = i;
        }
    }
    combo->setCurrentIndex(curIndex);
}

sql::compiler::Dialect selectedDialect(QComboBox *combo, sql::compiler::Dialect fallback) {
    if (!combo) return fallback;
    const auto parsed = sql::compiler::parseDialect(combo->currentData().toString().toStdString());
    return parsed.value_or(fallback);
}

} // namespace

void openSqlWorkloadAndSqoDialog(QWidget *parent,
                                 const QString &activeUri,
                                 sql::compiler::Dialect dialect,
                                 const QString &initialSql) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->setWindowTitle(quesail::trText(QStringLiteral("工作负载索引与语义优化")));
    dlg->resize(900, 640);

    auto *rootLayout = new QVBoxLayout(dlg);
    auto *tabs = new QTabWidget(dlg);
    rootLayout->addWidget(tabs);

    // Tab 1: Multi-SQL Workload Joint Index Solver
    auto *idxPage = new QWidget(tabs);
    auto *idxLayout = new QVBoxLayout(idxPage);
    auto *workloadEdit = new QPlainTextEdit(idxPage);
    workloadEdit->setPlaceholderText(quesail::trText(QStringLiteral("粘贴多条慢查询 SQL，以分号分隔")));
    workloadEdit->setPlainText(initialSql);
    auto *idxBtnRow = new QHBoxLayout();
    auto *solveBtn = new QPushButton(quesail::trText(QStringLiteral("执行联合索引求解")), idxPage);
    solveBtn->setProperty("primary", true);
    auto *copyDdlBtn = new QPushButton(quesail::trText(QStringLiteral("复制推荐 DDL")), idxPage);
    auto *idxSummary = new QLabel(quesail::trText(QStringLiteral("等待分析")), idxPage);
    idxBtnRow->addWidget(solveBtn);
    idxBtnRow->addWidget(copyDdlBtn);
    idxBtnRow->addWidget(idxSummary, 1);
    auto *idxList = new QListWidget(idxPage);
    idxLayout->addWidget(workloadEdit, 2);
    idxLayout->addLayout(idxBtnRow);
    idxLayout->addWidget(idxList, 3);
    tabs->addTab(idxPage, quesail::trText(QStringLiteral("多 SQL 联合索引求解")));

    QObject::connect(solveBtn, &QPushButton::clicked, dlg,
                     [activeUri, workloadEdit, idxList, idxSummary] {
        idxList->clear();
        std::vector<sql::optimizer::WorkloadQuery> queries;
        const QStringList parts = workloadEdit->toPlainText().split(QLatin1Char(';'));
        for (int i = 0; i < parts.size(); ++i) {
            const QString trimmed = parts[i].trimmed();
            if (!trimmed.isEmpty()) {
                queries.push_back(sql::optimizer::WorkloadQuery{trimmed.toStdString(), 1.0});
            }
        }
        const auto plan = quesail::desktop::EditorLspSession::shared().solveWorkloadIndexes(
            activeUri.toStdString(), queries);
        for (const auto &r : plan.redundantExistingIndexes) {
            idxList->addItem(quesail::trText(QStringLiteral("冗余索引：%1（%2）"))
                                 .arg(QString::fromStdString(r.indexName),
                                      QString::fromStdString(r.reason)));
        }
        for (const auto &c : plan.consolidatedRecommendations) {
            idxList->addItem(QString::fromStdString(c.createIndexDdl));
        }
        if (idxList->count() == 0) {
            idxList->addItem(quesail::trText(QStringLiteral("当前工作负载暂无新增索引建议")));
        }
        idxSummary->setText(quesail::trText(QStringLiteral("净收益：%1  |  优化查询：%2/%3"))
                                .arg(QString::number(plan.netWorkloadGain, 'f', 1),
                                     QString::number(plan.queriesImproved),
                                     QString::number(plan.totalQueries)));
    });
    QObject::connect(copyDdlBtn, &QPushButton::clicked, dlg, [idxList] {
        QStringList lines;
        for (int i = 0; i < idxList->count(); ++i) {
            if (auto *item = idxList->item(i)) lines.append(item->text());
        }
        QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    });

    // Tab 2: Constraint-Driven Semantic Query Optimization (SQO)
    auto *sqoPage = new QWidget(tabs);
    auto *sqoLayout = new QVBoxLayout(sqoPage);
    auto *sqoInput = new QPlainTextEdit(sqoPage);
    sqoInput->setPlaceholderText(quesail::trText(QStringLiteral("输入待语义优化的 SQL")));
    sqoInput->setPlainText(initialSql);
    auto *sqoBtn = new QPushButton(quesail::trText(QStringLiteral("运行语义查询优化")), sqoPage);
    sqoBtn->setProperty("primary", true);
    auto *sqoSummary = new QLabel(quesail::trText(QStringLiteral("等待分析")), sqoPage);
    auto *sqoRow = new QHBoxLayout();
    sqoRow->addWidget(sqoBtn);
    sqoRow->addWidget(sqoSummary, 1);
    auto *sqoOutput = new QPlainTextEdit(sqoPage);
    sqoOutput->setReadOnly(true);
    sqoOutput->setPlaceholderText(quesail::trText(QStringLiteral("优化后的 SQL 与规则说明将显示在此处")));
    sqoLayout->addWidget(sqoInput, 2);
    sqoLayout->addLayout(sqoRow);
    sqoLayout->addWidget(sqoOutput, 3);
    tabs->addTab(sqoPage, quesail::trText(QStringLiteral("语义查询优化")));

    QObject::connect(sqoBtn, &QPushButton::clicked, dlg,
                     [activeUri, sqoInput, sqoOutput, sqoSummary] {
        const auto rep = quesail::desktop::EditorLspSession::shared().optimizeSemantically(
            activeUri.toStdString(), sqoInput->toPlainText().toStdString());
        QStringList out;
        for (const auto &tr : rep.transformations) {
            out.append(QStringLiteral("-- [%1] %2")
                           .arg(QString::fromStdString(tr.ruleName),
                                QString::fromStdString(tr.explanation)));
        }
        if (!rep.optimizedSql.empty()) {
            out.append(QString::fromStdString(rep.optimizedSql));
        }
        sqoOutput->setPlainText(out.join(QLatin1Char('\n')));
        sqoSummary->setText(rep.planChanged
                                ? quesail::trText(QStringLiteral("命中 %1 条语义优化规则"))
                                      .arg(int(rep.transformations.size()))
                                : quesail::trText(QStringLiteral("未发现可消去的冗余连接或矛盾条件")));
    });

    (void)dialect;
    dlg->show();
}

void openSqlMigrationAndDiffDialog(QWidget *parent,
                                   const QString &activeUri,
                                   sql::compiler::Dialect sourceDialect,
                                   const QString &initialSql) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->setWindowTitle(quesail::trText(QStringLiteral("跨库迁移降级与差分验证")));
    dlg->resize(920, 660);

    auto *rootLayout = new QVBoxLayout(dlg);
    auto *topBar = new QHBoxLayout();
    auto *srcCombo = new Select(dlg);
    populateDialectCombo(srcCombo, sourceDialect);
    auto *dstCombo = new Select(dlg);
    populateDialectCombo(dstCombo, sql::compiler::Dialect::PostgreSQL);
    topBar->addWidget(new QLabel(quesail::trText(QStringLiteral("源方言")), dlg));
    topBar->addWidget(srcCombo);
    topBar->addWidget(new QLabel(quesail::trText(QStringLiteral("目标方言")), dlg));
    topBar->addWidget(dstCombo);
    topBar->addStretch(1);
    rootLayout->addLayout(topBar);

    auto *tabs = new QTabWidget(dlg);
    rootLayout->addWidget(tabs);

    // Tab 1: Multi-Dialect Colored E-Graph Extraction
    auto *mdPage = new QWidget(tabs);
    auto *mdLayout = new QVBoxLayout(mdPage);
    auto *mdInput = new QPlainTextEdit(mdPage);
    mdInput->setPlaceholderText(quesail::trText(QStringLiteral("输入待多方言最优改写的 SQL")));
    mdInput->setPlainText(initialSql);
    auto *mdBtn = new QPushButton(quesail::trText(QStringLiteral("提取多方言最优改写")), mdPage);
    mdBtn->setProperty("primary", true);
    auto *mdOutput = new QPlainTextEdit(mdPage);
    mdOutput->setReadOnly(true);
    mdLayout->addWidget(mdInput, 2);
    mdLayout->addWidget(mdBtn, 0, Qt::AlignLeft);
    mdLayout->addWidget(mdOutput, 3);
    tabs->addTab(mdPage, quesail::trText(QStringLiteral("多方言最优改写")));

    QObject::connect(mdBtn, &QPushButton::clicked, dlg, [activeUri, mdInput, mdOutput] {
        const std::vector<sql::compiler::DialectProfile> targets = {
            {sql::compiler::Dialect::PostgreSQL, sql::compiler::SqlExtension::None},
            {sql::compiler::Dialect::MySQL, sql::compiler::SqlExtension::None},
            {sql::compiler::Dialect::Oracle, sql::compiler::SqlExtension::None},
            {sql::compiler::Dialect::SQLServer, sql::compiler::SqlExtension::None}
        };
        const auto rep = quesail::desktop::EditorLspSession::shared().extractMultiDialectSql(
            activeUri.toStdString(), mdInput->toPlainText().toStdString(), targets);
        QStringList blocks;
        for (const auto &entry : rep.targets) {
            blocks.append(QStringLiteral("-- [%1] cost=%2\n%3")
                              .arg(QString::fromLatin1(sql::compiler::dialectName(entry.target.dialect)),
                                   QString::number(entry.bestCost, 'f', 1),
                                   QString::fromStdString(entry.sql)));
        }
        mdOutput->setPlainText(blocks.join(QStringLiteral("\n\n")));
    });

    // Tab 2: RVSDG Procedural Deep Lowering
    auto *procPage = new QWidget(tabs);
    auto *procLayout = new QVBoxLayout(procPage);
    auto *procInput = new QPlainTextEdit(procPage);
    procInput->setPlaceholderText(quesail::trText(QStringLiteral("粘贴待降级的存储过程或脚本")));
    procInput->setPlainText(initialSql);
    auto *procBtn = new QPushButton(quesail::trText(QStringLiteral("执行过程脚本深度降级")), procPage);
    procBtn->setProperty("primary", true);
    auto *procOutput = new QPlainTextEdit(procPage);
    procOutput->setReadOnly(true);
    procLayout->addWidget(procInput, 2);
    procLayout->addWidget(procBtn, 0, Qt::AlignLeft);
    procLayout->addWidget(procOutput, 3);
    tabs->addTab(procPage, quesail::trText(QStringLiteral("过程脚本深度降级")));

    QObject::connect(procBtn, &QPushButton::clicked, dlg,
                     [sourceDialect, srcCombo, dstCombo, procInput, procOutput] {
        const auto src = selectedDialect(srcCombo, sourceDialect);
        const auto dst = selectedDialect(dstCombo, sql::compiler::Dialect::PostgreSQL);
        const auto res = quesail::desktop::EditorLspSession::shared().lowerProceduralMigration(
            {src, sql::compiler::SqlExtension::None},
            {dst, sql::compiler::SqlExtension::None},
            procInput->toPlainText().toStdString());
        QStringList out;
        out.append(QString::fromStdString(res.loweredSql));
        for (const auto &n : res.notes) {
            out.append(QStringLiteral("-- [%1] %2")
                           .arg(QString::fromStdString(n.feature),
                                QString::fromStdString(n.summary)));
        }
        procOutput->setPlainText(out.join(QLatin1Char('\n')));
    });

    // Tab 3: Differential Test Suite Synthesis
    auto *diffPage = new QWidget(tabs);
    auto *diffLayout = new QVBoxLayout(diffPage);
    auto *diffSrc = new QPlainTextEdit(diffPage);
    diffSrc->setPlaceholderText(quesail::trText(QStringLiteral("输入源库 SQL")));
    diffSrc->setPlainText(initialSql);
    auto *diffBtn = new QPushButton(quesail::trText(QStringLiteral("生成双库差分回归脚本")), diffPage);
    diffBtn->setProperty("primary", true);
    auto *diffCopy = new QPushButton(quesail::trText(QStringLiteral("复制完整脚本")), diffPage);
    auto *diffBtnRow = new QHBoxLayout();
    diffBtnRow->addWidget(diffBtn);
    diffBtnRow->addWidget(diffCopy);
    diffBtnRow->addStretch(1);
    auto *diffOutput = new QPlainTextEdit(diffPage);
    diffOutput->setReadOnly(true);
    diffLayout->addWidget(diffSrc, 2);
    diffLayout->addLayout(diffBtnRow);
    diffLayout->addWidget(diffOutput, 3);
    tabs->addTab(diffPage, quesail::trText(QStringLiteral("双库差分回归生成")));

    QObject::connect(diffBtn, &QPushButton::clicked, dlg,
                     [activeUri, sourceDialect, srcCombo, dstCombo, diffSrc, diffOutput] {
        const auto src = selectedDialect(srcCombo, sourceDialect);
        const auto dst = selectedDialect(dstCombo, sql::compiler::Dialect::PostgreSQL);
        const std::string sqlText = diffSrc->toPlainText().toStdString();
        const auto suite = quesail::desktop::EditorLspSession::shared().synthesizeDifferentialTests(
            activeUri.toStdString(),
            {src, sql::compiler::SqlExtension::None},
            {dst, sql::compiler::SqlExtension::None},
            sqlText, sqlText);
        QStringList out;
        for (const auto &h : suite.hazards) {
            out.append(QStringLiteral("-- [HAZARD %1] %2")
                           .arg(QString::fromStdString(h.code),
                                QString::fromStdString(h.description)));
        }
        out.append(QStringLiteral("-- Source DDL"));
        for (const auto &s : suite.seedDdlSource) out.append(QString::fromStdString(s));
        out.append(QStringLiteral("-- Target DDL"));
        for (const auto &s : suite.seedDdlTarget) out.append(QString::fromStdString(s));
        out.append(QStringLiteral("-- Adversarial Seed INSERTs"));
        for (const auto &s : suite.seedInserts) out.append(QString::fromStdString(s));
        diffOutput->setPlainText(out.join(QLatin1Char('\n')));
    });
    QObject::connect(diffCopy, &QPushButton::clicked, dlg, [diffOutput] {
        QApplication::clipboard()->setText(diffOutput->toPlainText());
    });

    // Tab 4: Multi-Step DDL Migration Safety Prover & Auto-Rollback
    auto *migPage = new QWidget(tabs);
    auto *migLayout = new QVBoxLayout(migPage);
    auto *migInput = new QPlainTextEdit(migPage);
    migInput->setPlaceholderText(quesail::trText(QStringLiteral("粘贴待验证的 DDL 迁移脚本")));
    migInput->setPlainText(initialSql);
    auto *migBtnRow = new QHBoxLayout();
    auto *migBtn = new QPushButton(quesail::trText(QStringLiteral("执行迁移安全证明")), migPage);
    migBtn->setProperty("primary", true);
    auto *migCopyDown = new QPushButton(quesail::trText(QStringLiteral("复制回滚 SQL")), migPage);
    auto *migSummary = new QLabel(quesail::trText(QStringLiteral("等待验证")), migPage);
    migBtnRow->addWidget(migBtn);
    migBtnRow->addWidget(migCopyDown);
    migBtnRow->addWidget(migSummary, 1);
    auto *migOutput = new QPlainTextEdit(migPage);
    migOutput->setReadOnly(true);
    migOutput->setPlaceholderText(quesail::trText(QStringLiteral("迁移风险与自动合成的回滚 SQL 将显示在此处")));
    migLayout->addWidget(migInput, 2);
    migLayout->addLayout(migBtnRow);
    migLayout->addWidget(migOutput, 3);
    tabs->addTab(migPage, quesail::trText(QStringLiteral("迁移安全与自动回滚")));

    QObject::connect(migBtn, &QPushButton::clicked, dlg,
                     [activeUri, sourceDialect, srcCombo, migInput, migOutput, migSummary] {
        const auto d = selectedDialect(srcCombo, sourceDialect);
        const auto rep = quesail::desktop::EditorLspSession::shared().proveMigrationSafety(
            activeUri.toStdString(),
            {d, sql::compiler::SqlExtension::None},
            migInput->toPlainText().toStdString());
        QStringList out;
        for (const auto &h : rep.hazards) {
            const QString sevLabel = (h.severity == sql::optimizer::MigrationHazardSeverity::Blocking)
                                         ? QStringLiteral("BLOCKING")
                                         : (h.severity == sql::optimizer::MigrationHazardSeverity::Warning)
                                               ? QStringLiteral("WARNING")
                                               : QStringLiteral("INFO");
            out.append(QStringLiteral("-- [%1 %2] %3")
                           .arg(sevLabel,
                                QString::fromStdString(h.code),
                                QString::fromStdString(h.message)));
            if (!h.remediationHint.empty()) {
                out.append(QStringLiteral("--   fix: %1").arg(QString::fromStdString(h.remediationHint)));
            }
        }
        for (const auto &r : rep.irreversibleReasons) {
            out.append(QStringLiteral("-- [IRREVERSIBLE] %1").arg(QString::fromStdString(r)));
        }
        for (const auto &diff : rep.roundTripDiffs) {
            out.append(QStringLiteral("-- [ROUNDTRIP-DIFF] %1").arg(QString::fromStdString(diff)));
        }
        out.append(QStringLiteral("-- Down Migration SQL"));
        for (const auto &s : rep.downMigrationStatements) {
            out.append(QString::fromStdString(s));
        }
        migOutput->setPlainText(out.join(QLatin1Char('\n')));
        const QString statusText = rep.zeroDowntimeSafe
                                       ? quesail::trText(QStringLiteral("零停机安全"))
                                       : quesail::trText(QStringLiteral("存在阻断风险"));
        const QString revText = rep.reversible
                                    ? quesail::trText(QStringLiteral("可回滚"))
                                    : quesail::trText(QStringLiteral("不可完全回滚"));
        migSummary->setText(quesail::trText(QStringLiteral("%1 | %2 | 风险 %3 | 语句 %4"))
                                .arg(statusText,
                                     revText,
                                     QString::number(int(rep.hazards.size())),
                                     QString::number(int(rep.statementsAnalyzed))));
    });
    QObject::connect(migCopyDown, &QPushButton::clicked, dlg, [migOutput] {
        QApplication::clipboard()->setText(migOutput->toPlainText());
    });

    dlg->show();
}

} // namespace quesail::ui
