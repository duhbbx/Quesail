// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/typed_cell_editor.hpp"
#include "typed_cell_editor_delegate.hpp"

#include <QComboBox>
#include <QDate>
#include <QDateEdit>
#include <QDateTimeEdit>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardItemModel>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTime>
#include <QTimeEdit>

using namespace quesail;

class TypedCellEditorTest final : public QObject {
    Q_OBJECT

private slots:
    void classifyMySqlTypes();
    void classifyPostgresTypes();
    void classifyOracleTypes();
    void classifySqlServerTypes();
    void classifySqliteTypes();
    void classifyForeignKeyOverride();
    void parseEnumAndSetEscapedQuotes();
    void generateQuickValues();
    void formatAndParseDateTime();
    void booleanParsingAndFormatting();
    void validateAndFormatJson();
    void delegateCreatesTypedWidgetsOffscreen();
    void delegateCommitAndNullHandling();
};

namespace {

TableColumn makeColumn(const QString &name, const QString &type, bool nullable = true) {
    TableColumn col;
    col.name = name;
    col.type = type;
    col.nullable = nullable;
    return col;
}

} // namespace

void TypedCellEditorTest::classifyMySqlTypes() {
    auto enumSpec = classifyColumnEditorSpec(
        makeColumn(QStringLiteral("status"), QStringLiteral("enum('draft','published','archived')"), false),
        DatabaseKind::MySQL);
    QCOMPARE(enumSpec.kind, CellEditorKind::Enum);
    QCOMPARE(enumSpec.enumValues, (QStringList{QStringLiteral("draft"), QStringLiteral("published"), QStringLiteral("archived")}));
    QVERIFY(!enumSpec.nullable);

    auto setSpec = classifyColumnEditorSpec(
        makeColumn(QStringLiteral("flags"), QStringLiteral("SET('a','b','c') CHARACTER SET utf8mb4")),
        DatabaseKind::MySQL);
    QCOMPARE(setSpec.kind, CellEditorKind::Set);
    QCOMPARE(setSpec.enumValues, (QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}));

    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("active"), QStringLiteral("bit(1)")), DatabaseKind::MySQL).kind,
             CellEditorKind::Boolean);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("ok"), QStringLiteral("BOOLEAN")), DatabaseKind::MySQL).kind,
             CellEditorKind::Boolean);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("payload"), QStringLiteral("JSON")), DatabaseKind::MySQL).kind,
             CellEditorKind::Json);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("body"), QStringLiteral("longtext")), DatabaseKind::MySQL).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("summary"), QStringLiteral("mediumtext")), DatabaseKind::MySQL).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("d"), QStringLiteral("date")), DatabaseKind::MySQL).kind,
             CellEditorKind::Date);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("t"), QStringLiteral("time")), DatabaseKind::MySQL).kind,
             CellEditorKind::Time);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("dt"), QStringLiteral("datetime")), DatabaseKind::MySQL).kind,
             CellEditorKind::DateTime);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("amount"), QStringLiteral("decimal(12,2)")), DatabaseKind::MySQL).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("id"), QStringLiteral("bigint unsigned")), DatabaseKind::MySQL).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("title"), QStringLiteral("varchar(255)")), DatabaseKind::MySQL).kind,
             CellEditorKind::PlainText);
}

void TypedCellEditorTest::classifyPostgresTypes() {
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("flag"), QStringLiteral("bool")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::Boolean);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("doc"), QStringLiteral("jsonb")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::Json);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("id"), QStringLiteral("uuid")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::Uuid);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("ts"), QStringLiteral("timestamptz")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::DateTime);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("ts2"), QStringLiteral("timestamp with time zone")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::DateTime);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("notes"), QStringLiteral("text")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("price"), QStringLiteral("numeric(10,4)")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("ratio"), QStringLiteral("real")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("cost"), QStringLiteral("money")), DatabaseKind::PostgreSQL).kind,
             CellEditorKind::Numeric);
}

void TypedCellEditorTest::classifyOracleTypes() {
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("amt"), QStringLiteral("NUMBER(18,2)")), DatabaseKind::Oracle).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("content"), QStringLiteral("CLOB")), DatabaseKind::Oracle).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("created"), QStringLiteral("TIMESTAMP(6)")), DatabaseKind::Oracle).kind,
             CellEditorKind::DateTime);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("day"), QStringLiteral("DATE")), DatabaseKind::Oracle).kind,
             CellEditorKind::Date);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("name"), QStringLiteral("VARCHAR2(100)")), DatabaseKind::Oracle).kind,
             CellEditorKind::PlainText);
}

void TypedCellEditorTest::classifySqlServerTypes() {
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("uid"), QStringLiteral("uniqueidentifier")), DatabaseKind::SQLServer).kind,
             CellEditorKind::Uuid);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("enabled"), QStringLiteral("bit")), DatabaseKind::SQLServer).kind,
             CellEditorKind::Boolean);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("bio"), QStringLiteral("nvarchar(max)")), DatabaseKind::SQLServer).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("raw"), QStringLiteral("varchar(MAX)")), DatabaseKind::SQLServer).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("legacy"), QStringLiteral("ntext")), DatabaseKind::SQLServer).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("bal"), QStringLiteral("money")), DatabaseKind::SQLServer).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("updated"), QStringLiteral("datetime2(3)")), DatabaseKind::SQLServer).kind,
             CellEditorKind::DateTime);
}

void TypedCellEditorTest::classifySqliteTypes() {
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("n"), QStringLiteral("INTEGER")), DatabaseKind::SQLite).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("f"), QStringLiteral("REAL")), DatabaseKind::SQLite).kind,
             CellEditorKind::Numeric);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("s"), QStringLiteral("TEXT")), DatabaseKind::SQLite).kind,
             CellEditorKind::MultilineText);
    QCOMPARE(classifyColumnEditorSpec(makeColumn(QStringLiteral("g"), QStringLiteral("GUID")), DatabaseKind::SQLite).kind,
             CellEditorKind::Uuid);
}

void TypedCellEditorTest::classifyForeignKeyOverride() {
    const auto spec = classifyColumnEditorSpec(
        makeColumn(QStringLiteral("tenant_id"), QStringLiteral("uuid"), true),
        DatabaseKind::PostgreSQL,
        true);
    QCOMPARE(spec.kind, CellEditorKind::ForeignKey);
    QVERIFY(spec.hasForeignKey);
    QVERIFY(spec.supportsUuid);
    QVERIFY(spec.nullable);
}

void TypedCellEditorTest::parseEnumAndSetEscapedQuotes() {
    const QStringList escaped = parseEnumValuesFromColumnType(
        QStringLiteral("ENUM('it''s','can\\'t','a,b','line1\\nline2','back\\\\slash','')"));
    QCOMPARE(escaped.size(), 6);
    QCOMPARE(escaped.at(0), QStringLiteral("it's"));
    QCOMPARE(escaped.at(1), QStringLiteral("can't"));
    QCOMPARE(escaped.at(2), QStringLiteral("a,b"));
    QCOMPARE(escaped.at(3), QStringLiteral("line1\nline2"));
    QCOMPARE(escaped.at(4), QStringLiteral("back\\slash"));
    QCOMPARE(escaped.at(5), QStringLiteral(""));

    const QStringList setVals = parseEnumValuesFromColumnType(
        QStringLiteral("set('read','write','admin') COLLATE utf8mb4_bin"));
    QCOMPARE(setVals, (QStringList{QStringLiteral("read"), QStringLiteral("write"), QStringLiteral("admin")}));

    QVERIFY(parseEnumValuesFromColumnType(QStringLiteral("varchar(32)")).isEmpty());
}

void TypedCellEditorTest::generateQuickValues() {
    QVERIFY(!generateCellQuickValue(CellQuickValueKind::Null, DatabaseKind::PostgreSQL).isValid());
    QCOMPARE(generateCellQuickValue(CellQuickValueKind::EmptyString, DatabaseKind::MySQL).toString(), QString());

    const QString nowUtc = generateCellQuickValue(CellQuickValueKind::NowUtc, DatabaseKind::PostgreSQL).toString();
    QVERIFY(QRegularExpression(QStringLiteral("^\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2}$")).match(nowUtc).hasMatch());

    const QString nowLocal = generateCellQuickValue(CellQuickValueKind::NowLocal, DatabaseKind::MySQL).toString();
    QVERIFY(QRegularExpression(QStringLiteral("^\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2}$")).match(nowLocal).hasMatch());

    const QString today = generateCellQuickValue(CellQuickValueKind::TodayDate, DatabaseKind::Oracle).toString();
    QVERIFY(QRegularExpression(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$")).match(today).hasMatch());

    const QString uuid = generateCellQuickValue(CellQuickValueKind::UuidV4, DatabaseKind::PostgreSQL).toString();
    QVERIFY(QRegularExpression(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"))
                .match(uuid)
                .hasMatch());
    QVERIFY(!uuid.contains(QLatin1Char('{')));
}

void TypedCellEditorTest::formatAndParseDateTime() {
    const QDateTime sample(QDate(2026, 4, 15), QTime(9, 30, 45));
    QCOMPARE(formatEditedDateTimeValue(sample, CellEditorKind::Date), QStringLiteral("2026-04-15"));
    QCOMPARE(formatEditedDateTimeValue(sample, CellEditorKind::Time), QStringLiteral("09:30:45"));
    QCOMPARE(formatEditedDateTimeValue(sample, CellEditorKind::DateTime), QStringLiteral("2026-04-15 09:30:45"));
    QVERIFY(formatEditedDateTimeValue(QDateTime(), CellEditorKind::DateTime).isEmpty());

    QDateTime parsed;
    QVERIFY(parseCellDateTimeValue(QStringLiteral("2026-04-15"), CellEditorKind::Date, &parsed));
    QCOMPARE(parsed.date(), QDate(2026, 4, 15));
    QVERIFY(parseCellDateTimeValue(QStringLiteral("09:30:45"), CellEditorKind::Time, &parsed));
    QCOMPARE(parsed.time(), QTime(9, 30, 45));
    QVERIFY(parseCellDateTimeValue(QStringLiteral("2026-04-15 09:30:45"), CellEditorKind::DateTime, &parsed));
    QCOMPARE(parsed.date(), QDate(2026, 4, 15));
    QCOMPARE(parsed.time(), QTime(9, 30, 45));
}

void TypedCellEditorTest::booleanParsingAndFormatting() {
    QCOMPARE(parseCellBooleanValue(true), std::optional<bool>(true));
    QCOMPARE(parseCellBooleanValue(false), std::optional<bool>(false));
    QCOMPARE(parseCellBooleanValue(1), std::optional<bool>(true));
    QCOMPARE(parseCellBooleanValue(0), std::optional<bool>(false));
    QCOMPARE(parseCellBooleanValue(QStringLiteral("true")), std::optional<bool>(true));
    QCOMPARE(parseCellBooleanValue(QStringLiteral("FALSE")), std::optional<bool>(false));
    QCOMPARE(parseCellBooleanValue(QVariant()), std::optional<bool>(std::nullopt));
    QCOMPARE(formatCellBooleanValue(true, DatabaseKind::PostgreSQL), QStringLiteral("true"));
    QCOMPARE(formatCellBooleanValue(false, DatabaseKind::MySQL), QStringLiteral("0"));
}

void TypedCellEditorTest::validateAndFormatJson() {
    QString pretty;
    QString err;
    QVERIFY(validateAndFormatJsonCell(QStringLiteral("{\"a\":1,\"b\":[true,null]}"), &pretty, &err));
    QVERIFY(err.isEmpty());
    QVERIFY(pretty.contains(QLatin1Char('\n')));
    QVERIFY(pretty.contains(QStringLiteral("\"a\": 1")));

    QVERIFY(validateAndFormatJsonCell(QStringLiteral("42"), &pretty, &err));
    QCOMPARE(pretty, QStringLiteral("42"));
    QVERIFY(validateAndFormatJsonCell(QStringLiteral("null"), &pretty, &err));
    QCOMPARE(pretty, QStringLiteral("null"));
    QVERIFY(validateAndFormatJsonCell(QStringLiteral("\"hello\""), &pretty, &err));
    QCOMPARE(pretty, QStringLiteral("\"hello\""));

    QVERIFY(!validateAndFormatJsonCell(QStringLiteral("{bad json"), &pretty, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!validateAndFormatJsonCell(QStringLiteral("   "), &pretty, &err));
    QVERIFY(!err.isEmpty());
}

void TypedCellEditorTest::delegateCreatesTypedWidgetsOffscreen() {
    QTableView view;
    QStandardItemModel model(1, 7);
    model.setData(model.index(0, 0), QStringLiteral("true"));
    model.setData(model.index(0, 1), QStringLiteral("open"));
    model.setData(model.index(0, 2), QStringLiteral("2026-04-15 10:20:30"));
    model.setData(model.index(0, 3), QStringLiteral("550e8400-e29b-41d4-a716-446655440000"));
    model.setData(model.index(0, 4), QStringLiteral("{\"k\":1}"));
    model.setData(model.index(0, 5), QStringLiteral("42"));
    model.setData(model.index(0, 6), QStringLiteral("plain"));
    view.setModel(&model);

    quesail::ui::TypedCellEditorDelegate delegate(&view);
    delegate.setDialect(DatabaseKind::PostgreSQL);
    delegate.setColumnSpecProvider([](int col) {
        switch (col) {
        case 0: return classifyColumnEditorSpec(makeColumn(QStringLiteral("b"), QStringLiteral("bool")), DatabaseKind::PostgreSQL);
        case 1: return classifyColumnEditorSpec(makeColumn(QStringLiteral("e"), QStringLiteral("enum('open','closed')")), DatabaseKind::MySQL);
        case 2: return classifyColumnEditorSpec(makeColumn(QStringLiteral("ts"), QStringLiteral("timestamptz")), DatabaseKind::PostgreSQL);
        case 3: return classifyColumnEditorSpec(makeColumn(QStringLiteral("u"), QStringLiteral("uuid")), DatabaseKind::PostgreSQL);
        case 4: return classifyColumnEditorSpec(makeColumn(QStringLiteral("j"), QStringLiteral("jsonb")), DatabaseKind::PostgreSQL);
        case 5: return classifyColumnEditorSpec(makeColumn(QStringLiteral("fk"), QStringLiteral("bigint")), DatabaseKind::PostgreSQL, true);
        default: return classifyColumnEditorSpec(makeColumn(QStringLiteral("p"), QStringLiteral("varchar(32)")), DatabaseKind::PostgreSQL);
        }
    });

    QStyleOptionViewItem opt;
    opt.rect = QRect(0, 0, 220, 28);

    // Boolean -> QComboBox (Select)
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 0));
        delegate.setEditorData(ed, model.index(0, 0));
        auto *combo = qobject_cast<QComboBox *>(ed);
        QVERIFY(combo != nullptr);
        QCOMPARE(combo->currentText(), QStringLiteral("true"));
        QCOMPARE(combo->count(), 3);
        delegate.destroyEditor(ed, model.index(0, 0));
    }

    // Enum -> QComboBox (Select)
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 1));
        delegate.setEditorData(ed, model.index(0, 1));
        auto *combo = qobject_cast<QComboBox *>(ed);
        QVERIFY(combo != nullptr);
        QCOMPARE(combo->currentText(), QStringLiteral("open"));
        QCOMPARE(combo->count(), 3);
        delegate.destroyEditor(ed, model.index(0, 1));
    }

    // DateTime -> QDateTimeEdit + NOW + NULL
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 2));
        delegate.setEditorData(ed, model.index(0, 2));
        auto *dt = ed->findChild<QDateTimeEdit *>();
        QVERIFY(dt != nullptr);
        QCOMPARE(dt->date(), QDate(2026, 4, 15));
        QVERIFY(ed->findChild<QPushButton *>(QStringLiteral("typedNowButton")) != nullptr);
        QVERIFY(ed->findChild<QPushButton *>(QStringLiteral("typedNullButton")) != nullptr);
        delegate.destroyEditor(ed, model.index(0, 2));
    }

    // Uuid -> QLineEdit + UUID + NULL
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 3));
        delegate.setEditorData(ed, model.index(0, 3));
        auto *le = ed->findChild<QLineEdit *>();
        auto *uuidBtn = ed->findChild<QPushButton *>(QStringLiteral("typedUuidButton"));
        QVERIFY(le != nullptr);
        QVERIFY(uuidBtn != nullptr);
        QCOMPARE(le->text(), QStringLiteral("550e8400-e29b-41d4-a716-446655440000"));
        uuidBtn->click();
        QVERIFY(le->text() != QStringLiteral("550e8400-e29b-41d4-a716-446655440000"));
        QVERIFY(le->text().size() == 36);
        delegate.destroyEditor(ed, model.index(0, 3));
    }

    // Json -> QLineEdit + expand button
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 4));
        delegate.setEditorData(ed, model.index(0, 4));
        QVERIFY(ed->findChild<QLineEdit *>() != nullptr);
        QVERIFY(ed->findChild<QPushButton *>(QStringLiteral("typedExpandButton")) != nullptr);
        delegate.destroyEditor(ed, model.index(0, 4));
    }

    // ForeignKey -> QLineEdit + lookup button
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 5));
        delegate.setEditorData(ed, model.index(0, 5));
        QVERIFY(ed->findChild<QLineEdit *>() != nullptr);
        QVERIFY(ed->findChild<QPushButton *>(QStringLiteral("typedFkLookupButton")) != nullptr);
        delegate.destroyEditor(ed, model.index(0, 5));
    }

    // PlainText -> QLineEdit
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 6));
        delegate.setEditorData(ed, model.index(0, 6));
        auto *le = qobject_cast<QLineEdit *>(ed);
        QVERIFY(le != nullptr);
        QCOMPARE(le->text(), QStringLiteral("plain"));
        delegate.destroyEditor(ed, model.index(0, 6));
    }
}

void TypedCellEditorTest::delegateCommitAndNullHandling() {
    QTableView view;
    QStandardItemModel model(1, 2);
    model.setData(model.index(0, 0), QStringLiteral("2026-01-01"));
    model.setData(model.index(0, 1), QStringLiteral("false"));
    view.setModel(&model);

    quesail::ui::TypedCellEditorDelegate delegate(&view);
    delegate.setDialect(DatabaseKind::PostgreSQL);
    delegate.setColumnSpecProvider([](int col) {
        return col == 0
                   ? classifyColumnEditorSpec(makeColumn(QStringLiteral("d"), QStringLiteral("date")), DatabaseKind::PostgreSQL)
                   : classifyColumnEditorSpec(makeColumn(QStringLiteral("b"), QStringLiteral("bool")), DatabaseKind::PostgreSQL);
    });

    QStyleOptionViewItem opt;
    opt.rect = QRect(0, 0, 200, 28);

    // Date NULL button commits invalid QVariant.
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 0));
        delegate.setEditorData(ed, model.index(0, 0));
        auto *nullBtn = ed->findChild<QPushButton *>(QStringLiteral("typedNullButton"));
        QVERIFY(nullBtn != nullptr);
        nullBtn->click();
        delegate.setModelData(ed, &model, model.index(0, 0));
        QVERIFY(!model.index(0, 0).data(Qt::EditRole).isValid() || model.index(0, 0).data(Qt::EditRole).isNull());
        delegate.destroyEditor(ed, model.index(0, 0));
    }

    // Boolean Select commits "true".
    {
        QWidget *ed = delegate.createEditor(view.viewport(), opt, model.index(0, 1));
        delegate.setEditorData(ed, model.index(0, 1));
        auto *combo = qobject_cast<QComboBox *>(ed);
        QVERIFY(combo != nullptr);
        combo->setCurrentIndex(0);
        delegate.setModelData(ed, &model, model.index(0, 1));
        QCOMPARE(model.index(0, 1).data(Qt::EditRole).toString(), QStringLiteral("true"));
        delegate.destroyEditor(ed, model.index(0, 1));
    }
}

QTEST_MAIN(TypedCellEditorTest)
#include "typed_cell_editor_test.moc"
