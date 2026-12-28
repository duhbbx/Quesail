#pragma once

#include "schema_compare_pane.hpp"

#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

inline void verifySchemaCompareReviewReportExports(
    const SchemaComparePane::ChangeReviewReportInput &reportIn) {
    const QString md = SchemaComparePane::formatChangeReviewMarkdown(reportIn);
    QVERIFY(md.contains(QStringLiteral("# 结构变更审查报告")));
    QVERIFY(md.contains(QStringLiteral("StagingPG")));
    QVERIFY(md.contains(QStringLiteral("legacy_log_bak_prechange")));
    QVERIFY(md.contains(QStringLiteral("DROP TABLE \"prod\".\"new_orders\"")));
    QVERIFY(md.contains(QStringLiteral("## 对象差异明细")));

    const QString html = SchemaComparePane::formatChangeReviewHtml(reportIn);
    QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
    QVERIFY(html.contains(QStringLiteral("ProdPG &lt;Primary&gt;")));
    QVERIFY(html.contains(QStringLiteral("结构变更审查报告")));
    QVERIFY(html.contains(QStringLiteral("legacy_log_bak_prechange")));
    QVERIFY(html.contains(QStringLiteral("toc-sidebar")));
    QVERIFY(html.contains(QStringLiteral("<aside")));
    QVERIFY(html.contains(QStringLiteral("<nav")));
    QVERIFY(html.contains(QStringLiteral("#sec-overview")));
    QVERIFY(html.contains(QStringLiteral("#sec-stats")));
    QVERIFY(html.contains(QStringLiteral("#sec-objects")));
    QVERIFY(html.contains(QStringLiteral("#sec-warnings")));
    QVERIFY(html.contains(QStringLiteral("#sec-backup")));
    QVERIFY(html.contains(QStringLiteral("#sec-forward")));
    QVERIFY(html.contains(QStringLiteral("#sec-rollback")));
    QVERIFY(html.contains(QStringLiteral("#obj-0")));
    QVERIFY(html.contains(QStringLiteral("id=\"tocSearch\"")));
    QVERIFY(html.contains(QStringLiteral("@media print")));
    QVERIFY(!html.contains(QStringLiteral("http://"), Qt::CaseInsensitive));
    QVERIFY(!html.contains(QStringLiteral("https://"), Qt::CaseInsensitive));

    QTemporaryDir docxDir;
    QVERIFY(docxDir.isValid());
    const QString docxPath = docxDir.filePath(QStringLiteral("schema_review.docx"));
    QString docxErr;
    QVERIFY2(SchemaComparePane::exportChangeReviewDocx(reportIn, docxPath, &docxErr),
             qPrintable(docxErr));
    QFile docxFile(docxPath);
    QVERIFY(docxFile.open(QIODevice::ReadOnly));
    const QByteArray docxBytes = docxFile.readAll();
    QVERIFY(docxBytes.startsWith("PK"));
    QVERIFY(docxBytes.contains("[Content_Types].xml"));
    QVERIFY(docxBytes.contains("_rels/.rels"));
    QVERIFY(docxBytes.contains("word/styles.xml"));
    QVERIFY(docxBytes.contains("word/document.xml"));

    QByteArray docXmlBytes;
    QProcess unzipDoc;
    unzipDoc.start(QStringLiteral("unzip"),
                   QStringList{QStringLiteral("-p"), docxPath, QStringLiteral("word/document.xml")});
    if (unzipDoc.waitForFinished(5000) && unzipDoc.exitCode() == 0)
        docXmlBytes = unzipDoc.readAllStandardOutput();
    else
        docXmlBytes = docxBytes;

    const QString docXml = QString::fromUtf8(docXmlBytes);
    QVERIFY(docXml.contains(QStringLiteral("Heading2")));
    QVERIFY(docXml.contains(QStringLiteral("Heading3")));
    QVERIFY(docXml.contains(QStringLiteral("StagingPG")));
    QVERIFY(docXml.contains(QStringLiteral("ProdPG")));
    QVERIFY(docXml.contains(QStringLiteral("legacy_log_bak_prechange")));
    QVERIFY(docXml.contains(QStringLiteral("DROP TABLE")));
    QVERIFY(!docXml.contains(QStringLiteral("toc-sidebar")));
    QVERIFY(!docXml.contains(QStringLiteral("tocSearch")));
    QVERIFY(!docXml.contains(QStringLiteral("<script")));
}
