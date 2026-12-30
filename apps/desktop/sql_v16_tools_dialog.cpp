// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sql_v16_tools_dialog.hpp"
#include "components.hpp"
#include "editor_lsp_session.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QString uSemiringStatusLabel(sql::optimizer::USemiringStatus status) {
    switch (status) {
    case sql::optimizer::USemiringStatus::ProvenEquivalent:
        return quesail::trText(QStringLiteral("已证明语义等价"));
    case sql::optimizer::USemiringStatus::ProvenNotEquivalent:
        return quesail::trText(QStringLiteral("已证明语义不等价"));
    case sql::optimizer::USemiringStatus::Unknown:
        return quesail::trText(QStringLiteral("暂无法判定等价性"));
    }
    return quesail::trText(QStringLiteral("未知"));
}

} // namespace

void openSqlEquivalenceWitnessDialog(QWidget *parent,
                                     const QString &activeUri,
                                     const QString &initialSql) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->setWindowTitle(quesail::trText(QStringLiteral("SQL 等价性与反例验证")));
    dlg->resize(880, 620);

    auto *rootLayout = new QVBoxLayout(dlg);
    auto *tabs = new QTabWidget(dlg);
    rootLayout->addWidget(tabs);

    // Tab 1: Equivalence & Counterexample Witness
    auto *eqPage = new QWidget(tabs);
    auto *eqLayout = new QVBoxLayout(eqPage);
    auto *splitter = new QSplitter(Qt::Horizontal, eqPage);
    auto *lhsEdit = new QPlainTextEdit(splitter);
    lhsEdit->setPlaceholderText(quesail::trText(QStringLiteral("输入左侧原始 SQL")));
    lhsEdit->setPlainText(initialSql);
    auto *rhsEdit = new QPlainTextEdit(splitter);
    rhsEdit->setPlaceholderText(quesail::trText(QStringLiteral("输入右侧待比较 SQL")));
    splitter->addWidget(lhsEdit);
    splitter->addWidget(rhsEdit);
    eqLayout->addWidget(splitter, 1);

    auto *btnRow = new QHBoxLayout();
    auto *verifyBtn = new QPushButton(quesail::trText(QStringLiteral("校验等价性并生成反例")), eqPage);
    verifyBtn->setProperty("primary", true);
    auto *verdictLabel = new QLabel(quesail::trText(QStringLiteral("等待校验")), eqPage);
    btnRow->addWidget(verifyBtn);
    btnRow->addWidget(verdictLabel, 1);
    eqLayout->addLayout(btnRow);

    auto *witnessTable = new QTableWidget(0, 0, eqPage);
    witnessTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    witnessTable->horizontalHeader()->setStretchLastSection(true);
    eqLayout->addWidget(witnessTable, 1);

    auto *outputSummary = new QLabel(eqPage);
    outputSummary->setWordWrap(true);
    outputSummary->setProperty("i18nSkip", true);
    eqLayout->addWidget(outputSummary);

    QObject::connect(verifyBtn, &QPushButton::clicked, dlg,
                     [activeUri, lhsEdit, rhsEdit, verdictLabel, witnessTable, outputSummary] {
        const auto rep = quesail::desktop::EditorLspSession::shared().checkEquivalenceWithWitness(
            activeUri.toStdString(),
            lhsEdit->toPlainText().toUtf8().toStdString(),
            rhsEdit->toPlainText().toUtf8().toStdString());

        const QString statusStr = uSemiringStatusLabel(rep.verdict.status);
        const QString detail = QString::fromStdString(
            rep.verdict.divergenceReason.empty() ? rep.verdict.proofSummary
                                                 : rep.verdict.divergenceReason);
        verdictLabel->setText(quesail::trText(QStringLiteral("%1：%2")).arg(statusStr, detail));

        witnessTable->clear();
        witnessTable->setRowCount(0);
        witnessTable->setColumnCount(0);
        outputSummary->clear();

        if (rep.counterexample.found && !rep.counterexample.inputTables.empty()) {
            const auto &tbl = rep.counterexample.inputTables.front();
            witnessTable->setColumnCount(int(tbl.columns.size()));
            QStringList headers;
            for (const auto &col : tbl.columns) {
                headers.append(QString::fromStdString(tbl.tableName + "." + col));
            }
            witnessTable->setHorizontalHeaderLabels(headers);
            witnessTable->setRowCount(int(tbl.rows.size()));
            for (int r = 0; r < int(tbl.rows.size()); ++r) {
                const auto &row = tbl.rows[static_cast<std::size_t>(r)];
                for (int c = 0; c < int(row.size()) && c < int(tbl.columns.size()); ++c) {
                    const auto &cell = row[static_cast<std::size_t>(c)];
                    auto *item = new QTableWidgetItem(
                        cell.isNull ? QStringLiteral("NULL") : QString::fromStdString(cell.value));
                    witnessTable->setItem(r, c, item);
                }
            }
            QStringList lhsRows;
            for (const auto &s : rep.counterexample.lhsOutputRows) {
                lhsRows.append(QString::fromStdString(s));
            }
            QStringList rhsRows;
            for (const auto &s : rep.counterexample.rhsOutputRows) {
                rhsRows.append(QString::fromStdString(s));
            }
            outputSummary->setText(
                quesail::trText(QStringLiteral("LHS 输出：%1  |  RHS 输出：%2"))
                    .arg(lhsRows.isEmpty() ? QStringLiteral("(empty)") : lhsRows.join(QStringLiteral(", ")),
                         rhsRows.isEmpty() ? QStringLiteral("(empty)") : rhsRows.join(QStringLiteral(", "))));
        }
    });
    tabs->addTab(eqPage, quesail::trText(QStringLiteral("等价性与反例")));

    // Tab 2: AI Hallucination Validator & Auto-Repair
    auto *aiPage = new QWidget(tabs);
    auto *aiLayout = new QVBoxLayout(aiPage);
    auto *aiInput = new QPlainTextEdit(aiPage);
    aiInput->setPlaceholderText(quesail::trText(QStringLiteral("粘贴待校验的 AI 生成 SQL")));
    aiInput->setPlainText(initialSql);
    aiLayout->addWidget(aiInput, 1);

    auto *aiBtnRow = new QHBoxLayout();
    auto *validateBtn = new QPushButton(quesail::trText(QStringLiteral("执行防幻觉校验")), aiPage);
    validateBtn->setProperty("primary", true);
    auto *aiStatus = new QLabel(quesail::trText(QStringLiteral("等待校验")), aiPage);
    aiBtnRow->addWidget(validateBtn);
    aiBtnRow->addWidget(aiStatus, 1);
    aiLayout->addLayout(aiBtnRow);

    auto *aiOutput = new QPlainTextEdit(aiPage);
    aiOutput->setReadOnly(true);
    aiOutput->setPlaceholderText(quesail::trText(QStringLiteral("自动修复后的 SQL 将显示在此处")));
    aiLayout->addWidget(aiOutput, 1);

    QObject::connect(validateBtn, &QPushButton::clicked, dlg,
                     [activeUri, aiInput, aiStatus, aiOutput] {
        const auto rep = quesail::desktop::EditorLspSession::shared().validateAiSql(
            activeUri.toStdString(),
            aiInput->toPlainText().toUtf8().toStdString());
        if (rep.valid) {
            aiStatus->setText(quesail::trText(QStringLiteral("校验通过，未发现幻觉表或列")));
        } else if (rep.autoRepaired) {
            aiStatus->setText(quesail::trText(QStringLiteral("已自动修复 %1 处幻觉引用")).arg(int(rep.issues.size())));
        } else {
            aiStatus->setText(quesail::trText(QStringLiteral("发现 %1 处问题，需人工确认")).arg(int(rep.issues.size())));
        }
        aiOutput->setPlainText(QString::fromStdString(rep.repairedSql));
    });
    tabs->addTab(aiPage, quesail::trText(QStringLiteral("AI 防幻觉校验")));

    dlg->show();
}

void openSqlStyleAndPatternDslDialog(QWidget *parent,
                                     const QString &activeUri,
                                     sql::compiler::Dialect dialect,
                                     const QString &activeSql) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->setWindowTitle(quesail::trText(QStringLiteral("SQL 风格学习与模式检测")));
    dlg->resize(820, 560);

    auto *rootLayout = new QVBoxLayout(dlg);
    auto *tabs = new QTabWidget(dlg);
    rootLayout->addWidget(tabs);

    // Tab 1: Repository Format Style Inference
    auto *stylePage = new QWidget(tabs);
    auto *styleLayout = new QVBoxLayout(stylePage);
    auto *sampleEdit = new QPlainTextEdit(stylePage);
    sampleEdit->setPlaceholderText(quesail::trText(QStringLiteral("粘贴团队标准 SQL 样本用于自动推断格式化风格")));
    sampleEdit->setPlainText(activeSql);
    styleLayout->addWidget(sampleEdit, 1);

    auto *styleBtnRow = new QHBoxLayout();
    auto *inferBtn = new QPushButton(quesail::trText(QStringLiteral("推断格式化风格")), stylePage);
    inferBtn->setProperty("primary", true);
    auto *copyBtn = new QPushButton(quesail::trText(QStringLiteral("复制 JSON 配置")), stylePage);
    auto *confLabel = new QLabel(quesail::trText(QStringLiteral("置信度：-")), stylePage);
    styleBtnRow->addWidget(inferBtn);
    styleBtnRow->addWidget(copyBtn);
    styleBtnRow->addWidget(confLabel, 1);
    styleLayout->addLayout(styleBtnRow);

    auto *jsonOut = new QPlainTextEdit(stylePage);
    jsonOut->setReadOnly(true);
    styleLayout->addWidget(jsonOut, 1);

    QObject::connect(inferBtn, &QPushButton::clicked, dlg,
                     [dialect, sampleEdit, confLabel, jsonOut] {
        const std::string utf8 = sampleEdit->toPlainText().toUtf8().toStdString();
        const auto rep = quesail::desktop::EditorLspSession::shared().inferFormatStyle(
            dialect, {utf8});
        confLabel->setText(
            quesail::trText(QStringLiteral("置信度：%1%")).arg(int(rep.confidence * 100.0)));
        jsonOut->setPlainText(QString::fromStdString(rep.jsonConfig));
    });
    QObject::connect(copyBtn, &QPushButton::clicked, dlg, [jsonOut] {
        if (auto *cb = QApplication::clipboard()) {
            cb->setText(jsonOut->toPlainText());
        }
    });
    tabs->addTab(stylePage, quesail::trText(QStringLiteral("风格自学习")));

    // Tab 2: Ast-Grep SQL Pattern DSL
    auto *dslPage = new QWidget(tabs);
    auto *dslLayout = new QVBoxLayout(dslPage);
    auto *dslEdit = new QPlainTextEdit(dslPage);
    dslEdit->setPlainText(QStringLiteral(
        "rule no-nvl\n"
        "title: Prefer COALESCE over NVL\n"
        "severity: warning\n"
        "pattern: NVL($A, $B)\n"
        "rewrite: COALESCE($A, $B)\n"));
    dslLayout->addWidget(dslEdit, 1);

    auto *runDslBtn = new QPushButton(quesail::trText(QStringLiteral("运行模式检测")), dslPage);
    runDslBtn->setProperty("primary", true);
    dslLayout->addWidget(runDslBtn);

    auto *hitsList = new QListWidget(dslPage);
    dslLayout->addWidget(hitsList, 1);

    QObject::connect(runDslBtn, &QPushButton::clicked, dlg,
                     [activeUri, dslEdit, hitsList] {
        hitsList->clear();
        const auto diags = quesail::desktop::EditorLspSession::shared().lintWithPatternDsl(
            activeUri.toStdString(),
            dslEdit->toPlainText().toUtf8().toStdString());
        if (diags.empty()) {
            hitsList->addItem(quesail::trText(QStringLiteral("未命中模式规则")));
            return;
        }
        for (const auto &d : diags) {
            hitsList->addItem(
                QStringLiteral("[%1] %2").arg(QString::fromStdString(d.ruleId),
                                              QString::fromStdString(d.message)));
        }
    });
    tabs->addTab(dslPage, quesail::trText(QStringLiteral("Pattern DSL 检测")));

    dlg->show();
}

} // namespace quesail::ui
