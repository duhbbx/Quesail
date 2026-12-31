#include "import_wizard_dialog.hpp"
#include "task_tracker.hpp"
#include "quesail/i18n.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QTextStream>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <stdexcept>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringConverter>
#endif

namespace {

constexpr int kPreviewMaxRows = 200;
constexpr int kPreviewMaxCols = 256;
constexpr int kSqlPreviewMaxRows = 20;
constexpr int kMaxImportErrors = 100;
constexpr int kImportBatchSize = 100;

struct ImportColumnMapping {
    int sourceIndex = -1;
    quesail::TableColumn targetColumn;
};

struct ImportRequest {
    quesail::ConnectionProfile profile;
    quesail::CatalogNode tableNode;
    QString filePath;
    bool isXlsx = false;
    int sheetIndex = 0;
    QChar csvDelimiter = QLatin1Char(',');
    bool firstRowHeader = true;
    bool emptyAsNull = true;
    bool commaDecimal = false;
    bool useTransaction = true;
    bool stopOnError = true;
    ImportWizardDialog::ImportConflictMode conflictMode =
        ImportWizardDialog::ImportConflictMode::FailOnConflict;
    QStringList primaryKeyColumns;
    QVector<ImportColumnMapping> mappings;
};

QChar detectCsvDelimiter(const QString &path) {
    if (path.endsWith(QStringLiteral(".tsv"), Qt::CaseInsensitive))
        return QLatin1Char('\t');

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QLatin1Char(',');

    QTextStream stream(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    stream.setEncoding(QStringConverter::Utf8);
#else
    stream.setCodec("UTF-8");
#endif
    const QString sample = stream.read(16384);
    int commas = 0, tabs = 0, semicolons = 0;
    bool inQuotes = false;
    int lines = 0;
    for (int i = 0; i < sample.size() && lines < 16; ++i) {
        const QChar ch = sample.at(i);
        if (ch == QLatin1Char('"')) {
            if (inQuotes && i + 1 < sample.size() && sample.at(i + 1) == QLatin1Char('"'))
                ++i;
            else
                inQuotes = !inQuotes;
        } else if (!inQuotes) {
            if (ch == QLatin1Char(',')) ++commas;
            else if (ch == QLatin1Char('\t')) ++tabs;
            else if (ch == QLatin1Char(';')) ++semicolons;
            else if (ch == QLatin1Char('\n')) ++lines;
        }
    }
    if (tabs > commas && tabs >= semicolons)
        return QLatin1Char('\t');
    if (semicolons > commas && semicolons > tabs)
        return QLatin1Char(';');
    return QLatin1Char(',');
}

bool streamCsvRows(const QString &path,
                   QChar delimiter,
                   const std::function<bool(const QVector<QVariant> &)> &onRow,
                   const quesail::Cancellation &cancel) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(quesail::trText(QStringLiteral("无法打开文件：%1")).arg(file.errorString()).toStdString());

    QTextStream stream(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    stream.setEncoding(QStringConverter::Utf8);
#else
    stream.setCodec("UTF-8");
#endif

    bool firstChunk = true;
    bool inQuotes = false;
    bool pendingQuote = false;
    bool atFieldStart = true;
    bool skipNextLf = false;
    bool sawAnyInRow = false;
    QString field = QStringLiteral("");
    QVector<QVariant> row;

    auto emitRow = [&]() -> bool {
        if (!sawAnyInRow && row.isEmpty())
            return true;
        row.push_back(field);
        field = QStringLiteral("");
        atFieldStart = true;
        sawAnyInRow = false;
        const bool cont = onRow ? onRow(row) : true;
        row.clear();
        return cont;
    };

    while (!stream.atEnd()) {
        if (cancel && cancel->load())
            return false;
        QString chunk = stream.read(16384);
        if (firstChunk) {
            firstChunk = false;
            if (!chunk.isEmpty() && chunk.front().unicode() == 0xFEFF)
                chunk.remove(0, 1);
        }
        for (int i = 0; i < chunk.size(); ++i) {
            const QChar ch = chunk.at(i);
            if (skipNextLf) {
                skipNextLf = false;
                if (ch == QLatin1Char('\n'))
                    continue;
            }
            if (inQuotes) {
                if (pendingQuote) {
                    pendingQuote = false;
                    if (ch == QLatin1Char('"')) {
                        field += QLatin1Char('"');
                        continue;
                    }
                    inQuotes = false;
                } else {
                    if (ch == QLatin1Char('"')) {
                        pendingQuote = true;
                    } else {
                        field += ch;
                    }
                    continue;
                }
            }

            if (atFieldStart && ch == QLatin1Char('"')) {
                inQuotes = true;
                atFieldStart = false;
                sawAnyInRow = true;
            } else if (ch == delimiter) {
                row.push_back(field);
                field = QStringLiteral("");
                atFieldStart = true;
                sawAnyInRow = true;
            } else if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
                if (ch == QLatin1Char('\r'))
                    skipNextLf = true;
                if (!emitRow())
                    return true;
            } else {
                field += ch;
                atFieldStart = false;
                sawAnyInRow = true;
            }
        }
    }

    if (cancel && cancel->load())
        return false;
    if (sawAnyInRow || !row.isEmpty() || !field.isEmpty())
        emitRow();
    return true;
}

QString quotedFallbackLiteral(const QVariant &value, quesail::DatabaseKind kind) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int type = value.userType();
    if (type == QMetaType::Bool)
        return quesail::usesPostgresResultValues(kind)
            ? (value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE"))
            : (value.toBool() ? QStringLiteral("1") : QStringLiteral("0"));
    if (type == QMetaType::Int || type == QMetaType::UInt ||
        type == QMetaType::LongLong || type == QMetaType::ULongLong ||
        type == QMetaType::Short || type == QMetaType::UShort ||
        type == QMetaType::SChar || type == QMetaType::UChar)
        return value.toString();
    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (std::isfinite(d))
            return QString::number(d, 'g', 17);
    }
    if (type == QMetaType::QByteArray) {
        const QString hex = QString::fromLatin1(value.toByteArray().toHex());
        if (quesail::usesPostgresResultValues(kind))
            return QStringLiteral("decode('") + hex + QStringLiteral("','hex')");
        if (kind == quesail::DatabaseKind::SQLServer || kind == quesail::DatabaseKind::Dameng)
            return QStringLiteral("0x") + hex;
        return QStringLiteral("X'") + hex + QLatin1Char('\'');
    }
    QString text = value.toString();
    const bool pgEscape = quesail::usesPostgresResultValues(kind) && text.contains(QLatin1Char('\\'));
    if (pgEscape)
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return (pgEscape ? QStringLiteral("E'") : QStringLiteral("'")) + text + QLatin1Char('\'');
}

QVariant normalizeImportValue(QVariant value, bool emptyAsNull) {
    if (!value.isValid() || value.isNull())
        return emptyAsNull ? QVariant() : QVariant(QStringLiteral(""));
    if (value.userType() == QMetaType::QString && value.toString().isEmpty())
        return emptyAsNull ? QVariant() : QVariant(QStringLiteral(""));
    return value;
}

struct InsertStatementTemplate {
    QString prefix;
    QString suffix;
    bool nativeConflictSupported = true;
    QString unsupportedReason;
};

QStringList mappedPrimaryKeys(const quesail::TableDefinition &tableDef,
                              const QVector<ImportColumnMapping> &mappings) {
    QList<QPair<int, QString>> pks;
    for (const auto &col : tableDef.columns) {
        if (col.primaryKey <= 0)
            continue;
        const bool mapped = std::any_of(mappings.cbegin(), mappings.cend(), [&](const auto &m) {
            return m.targetColumn.name.compare(col.name, Qt::CaseInsensitive) == 0;
        });
        if (mapped)
            pks.append({col.primaryKey, col.name});
    }
    std::stable_sort(pks.begin(), pks.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });
    QStringList names;
    names.reserve(pks.size());
    for (const auto &entry : pks)
        names << entry.second;
    return names;
}

InsertStatementTemplate makeInsertTemplate(quesail::DatabaseKind kind,
                                           const QString &qualifiedTable,
                                           const QStringList &targetColumns,
                                           ImportWizardDialog::ImportConflictMode conflictMode,
                                           const QStringList &primaryKeyColumns) {
    QStringList quotedColumns;
    quotedColumns.reserve(targetColumns.size());
    for (const QString &col : targetColumns)
        quotedColumns << quesail::quoteIdentifier(col, kind);

    const QString colList = quotedColumns.join(QStringLiteral(", "));
    const QString standardPrefix = QStringLiteral("INSERT INTO ") + qualifiedTable +
                                   QStringLiteral(" (") + colList + QStringLiteral(") VALUES (");
    if (conflictMode == ImportWizardDialog::ImportConflictMode::FailOnConflict)
        return {standardPrefix, QStringLiteral(")"), true, {}};

    const bool mysqlUpsertFamily = quesail::isMySqlFamily(kind) || quesail::isAnalyticalMySql(kind) ||
        kind == quesail::DatabaseKind::TiDB || kind == quesail::DatabaseKind::OceanBase;
    const bool pgUpsertFamily = kind == quesail::DatabaseKind::SQLite ||
        quesail::usesRemoteSqliteDialect(kind) || quesail::usesPostgresResultValues(kind) ||
        quesail::usesPostgresCompatibleSql(kind) || quesail::isDistributedPostgres(kind) ||
        kind == quesail::DatabaseKind::DuckDb || kind == quesail::DatabaseKind::Hologres;

    if (conflictMode == ImportWizardDialog::ImportConflictMode::IgnoreDuplicates) {
        if (mysqlUpsertFamily) {
            return {
                QStringLiteral("INSERT IGNORE INTO ") + qualifiedTable +
                    QStringLiteral(" (") + colList + QStringLiteral(") VALUES ("),
                QStringLiteral(")"),
                true,
                {}
            };
        }
        if (kind == quesail::DatabaseKind::SQLite || quesail::usesRemoteSqliteDialect(kind)) {
            return {
                QStringLiteral("INSERT OR IGNORE INTO ") + qualifiedTable +
                    QStringLiteral(" (") + colList + QStringLiteral(") VALUES ("),
                QStringLiteral(")"),
                true,
                {}
            };
        }
        if (pgUpsertFamily)
            return {standardPrefix, QStringLiteral(") ON CONFLICT DO NOTHING"), true, {}};
        return {standardPrefix, QStringLiteral(")"), false,
                QStringLiteral("-- 当前数据库方言暂不支持原生冲突忽略 INSERT，已回退为标准 INSERT INTO")};
    }

    if (primaryKeyColumns.isEmpty()) {
        return {standardPrefix, QStringLiteral(")"), false,
                QStringLiteral("-- 未检测到已映射的主键列，无法生成按主键更新 (Upsert) 语句")};
    }

    QSet<QString> pkSet;
    for (const QString &pk : primaryKeyColumns)
        pkSet.insert(pk.toLower());

    QStringList quotedPks;
    quotedPks.reserve(primaryKeyColumns.size());
    for (const QString &pk : primaryKeyColumns)
        quotedPks << quesail::quoteIdentifier(pk, kind);

    QStringList updateTargets;
    for (const QString &col : targetColumns) {
        if (!pkSet.contains(col.toLower()))
            updateTargets << quesail::quoteIdentifier(col, kind);
    }

    if (mysqlUpsertFamily) {
        const QStringList &assignCols = updateTargets.isEmpty() ? QStringList{quotedPks.front()} : updateTargets;
        QStringList assignments;
        assignments.reserve(assignCols.size());
        for (const QString &qCol : assignCols)
            assignments << qCol + QStringLiteral(" = VALUES(") + qCol + QLatin1Char(')');
        return {
            standardPrefix,
            QStringLiteral(") ON DUPLICATE KEY UPDATE ") + assignments.join(QStringLiteral(", ")),
            true,
            {}
        };
    }

    if (pgUpsertFamily) {
        if (updateTargets.isEmpty()) {
            return {
                standardPrefix,
                QStringLiteral(") ON CONFLICT (") + quotedPks.join(QStringLiteral(", ")) + QStringLiteral(") DO NOTHING"),
                true,
                {}
            };
        }
        QStringList assignments;
        assignments.reserve(updateTargets.size());
        for (const QString &qCol : updateTargets)
            assignments << qCol + QStringLiteral(" = EXCLUDED.") + qCol;
        return {
            standardPrefix,
            QStringLiteral(") ON CONFLICT (") + quotedPks.join(QStringLiteral(", ")) +
                QStringLiteral(") DO UPDATE SET ") + assignments.join(QStringLiteral(", ")),
            true,
            {}
        };
    }

    return {standardPrefix, QStringLiteral(")"), false,
            QStringLiteral("-- 当前数据库方言暂不支持按主键更新 (Upsert) INSERT，已回退为标准 INSERT INTO")};
}

QString cellSummary(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
    QString text = v.toString();
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    if (text.size() > 80)
        return text.left(80) + QStringLiteral("…");
    return text;
}

QString formatPreviewSqlLiteral(const QString &value, quesail::DatabaseKind kind, bool emptyAsNull) {
    if (emptyAsNull && value.isEmpty())
        return QStringLiteral("NULL");
    QString escaped = value;
    const bool pgEscape = quesail::usesPostgresResultValues(kind) && escaped.contains(QLatin1Char('\\'));
    if (pgEscape)
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return (pgEscape ? QStringLiteral("E'") : QStringLiteral("'")) + escaped + QLatin1Char('\'');
}

} // namespace

class ImportMappingModel final : public QAbstractTableModel {
public:
    struct Entry {
        int sourceIndex = -1;
        QString sourceName;
        QString sampleValue;
        int targetIndex = -1; // -1 means ignore
    };

    explicit ImportMappingModel(const quesail::TableDefinition &tableDef, QObject *parent = nullptr)
        : QAbstractTableModel(parent), tableDef_(tableDef) {}

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(entries_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("源列"));
        case 1: return quesail::trText(QStringLiteral("示例值"));
        case 2: return quesail::trText(QStringLiteral("目标字段"));
        case 3: return quesail::trText(QStringLiteral("目标类型"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
            return {};
        const auto &entry = entries_.at(index.row());
        if (role == Qt::ForegroundRole && index.column() == 2 && entry.targetIndex < 0)
            return QColor(QStringLiteral("#7e8fa2"));
        if (role != Qt::DisplayRole && role != Qt::EditRole)
            return {};
        switch (index.column()) {
        case 0: return entry.sourceName;
        case 1: return entry.sampleValue;
        case 2:
            if (role == Qt::EditRole)
                return entry.targetIndex;
            return entry.targetIndex >= 0 && entry.targetIndex < tableDef_.columns.size()
                ? tableDef_.columns.at(entry.targetIndex).name
                : QStringLiteral("<忽略>");
        case 3: {
            if (entry.targetIndex < 0 || entry.targetIndex >= tableDef_.columns.size())
                return QString();
            const auto &col = tableDef_.columns.at(entry.targetIndex);
            QStringList tags;
            if (!col.type.isEmpty())
                tags << col.type;
            if (col.primaryKey > 0)
                tags << QStringLiteral("PK");
            if (!col.nullable)
                tags << QStringLiteral("NOT NULL");
            return tags.join(QStringLiteral(" · "));
        }
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        auto f = QAbstractTableModel::flags(index);
        if (index.isValid() && index.column() == 2)
            f |= Qt::ItemIsEditable;
        return f;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (role != Qt::EditRole || !index.isValid() || index.column() != 2)
            return false;
        const int targetIdx = value.toInt();
        if (targetIdx < -1 || targetIdx >= tableDef_.columns.size())
            return false;
        if (entries_[index.row()].targetIndex == targetIdx)
            return true;
        entries_[index.row()].targetIndex = targetIdx;
        emit dataChanged(this->index(index.row(), 2), this->index(index.row(), 3));
        return true;
    }

    void setSourceColumns(const QStringList &columns, const QVector<QVector<QVariant>> &rows) {
        beginResetModel();
        entries_.clear();
        entries_.reserve(columns.size());
        for (int c = 0; c < columns.size(); ++c) {
            Entry e;
            e.sourceIndex = c;
            e.sourceName = columns.at(c).isEmpty() ? quesail::trText(QStringLiteral("列 %1")).arg(c + 1) : columns.at(c);
            for (const auto &row : rows) {
                const QVariant cell = row.value(c);
                if (cell.isValid() && !cell.isNull() && !cell.toString().isEmpty()) {
                    e.sampleValue = cellSummary(cell);
                    break;
                }
            }
            e.targetIndex = findMatch(e.sourceName);
            entries_.push_back(std::move(e));
        }
        endResetModel();
    }

    void autoMatch() {
        if (entries_.isEmpty())
            return;
        for (int i = 0; i < entries_.size(); ++i)
            entries_[i].targetIndex = findMatch(entries_.at(i).sourceName);
        emit dataChanged(index(0, 2), index(int(entries_.size()) - 1, 3));
    }

    void clearMappings() {
        if (entries_.isEmpty())
            return;
        for (int i = 0; i < entries_.size(); ++i)
            entries_[i].targetIndex = -1;
        emit dataChanged(index(0, 2), index(int(entries_.size()) - 1, 3));
    }

    QVector<ImportColumnMapping> activeMappings() const {
        QVector<ImportColumnMapping> out;
        for (const auto &e : entries_) {
            if (e.targetIndex >= 0 && e.targetIndex < tableDef_.columns.size())
                out.push_back({e.sourceIndex, tableDef_.columns.at(e.targetIndex)});
        }
        return out;
    }

    const QVector<quesail::TableColumn> &targetColumns() const { return tableDef_.columns; }

private:
    int findMatch(const QString &sourceName) const {
        const QString trimmed = sourceName.trimmed();
        if (trimmed.isEmpty())
            return -1;
        for (int i = 0; i < tableDef_.columns.size(); ++i) {
            if (tableDef_.columns.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0)
                return i;
        }
        return -1;
    }

    quesail::TableDefinition tableDef_;
    QVector<Entry> entries_;
};

class MappingTargetDelegate final : public QStyledItemDelegate {
public:
    explicit MappingTargetDelegate(const ImportMappingModel *model, QObject *parent = nullptr)
        : QStyledItemDelegate(parent), model_(model) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override {
        auto *combo = new quesail::ui::Select(parent);
        combo->addItem(QStringLiteral("<忽略>"), -1);
        const auto &cols = model_->targetColumns();
        for (int i = 0; i < cols.size(); ++i) {
            const auto &col = cols.at(i);
            const QString label = col.type.isEmpty()
                ? col.name
                : QStringLiteral("%1 (%2)").arg(col.name, col.type);
            combo->addItem(label, i);
        }
        connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this, combo](int) {
            auto *self = const_cast<MappingTargetDelegate *>(this);
            emit self->commitData(combo);
            emit self->closeEditor(combo);
        });
        return combo;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        const int targetIdx = index.data(Qt::EditRole).toInt();
        const int comboIdx = combo->findData(targetIdx);
        combo->setCurrentIndex(comboIdx >= 0 ? comboIdx : 0);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        model->setData(index, combo->currentData(), Qt::EditRole);
    }

private:
    const ImportMappingModel *model_;
};

class ImportPreviewModel final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(rows_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(columns_.size());
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        return columns_.value(section);
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const QVariant value = rows_.at(index.row()).value(index.column());
        const bool isNull = !value.isValid() || value.isNull();
        if (role == Qt::ForegroundRole && isNull)
            return QColor(QStringLiteral("#8291a1"));
        if (role != Qt::DisplayRole && role != Qt::ToolTipRole)
            return {};
        if (isNull)
            return QStringLiteral("NULL");
        QString text = value.userType() == QMetaType::QByteArray
            ? QString::fromLatin1(value.toByteArray().toHex())
            : value.toString();
        const int maxLen = role == Qt::ToolTipRole ? 1024 : 160;
        return text.size() > maxLen ? text.left(maxLen) + QStringLiteral("…") : text;
    }

    void setPreview(QStringList columns, QVector<QVector<QVariant>> rows) {
        beginResetModel();
        columns_ = std::move(columns);
        rows_ = std::move(rows);
        endResetModel();
    }

private:
    QStringList columns_;
    QVector<QVector<QVariant>> rows_;
};

ImportWizardDialog::ImportWizardDialog(const quesail::ConnectionProfile &profile,
                                       const quesail::CatalogNode &tableNode,
                                       const quesail::TableDefinition &tableDef,
                                       QWidget *parent)
    : quesail::ui::Dialog(parent), profile_(profile), tableNode_(tableNode), tableDef_(tableDef) {
    setObjectName(QStringLiteral("importWizardDialog"));
    setWindowTitle(QStringLiteral("导入数据"));
    resize(880, 660);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    auto *titleLabel = new QLabel(QStringLiteral("导入数据到表"), this);
    titleLabel->setObjectName(QStringLiteral("sectionTitle"));
    headerRow->addWidget(titleLabel);
    const QString targetText = quesail::tableQualifiedName(profile_, tableNode_).isEmpty()
        ? tableNode_.object
        : quesail::tableQualifiedName(profile_, tableNode_);
    headerRow->addWidget(quesail::ui::makeBadgeLabel(targetText, QStringLiteral("dev"), this));
    headerRow->addStretch();
    root->addLayout(headerRow);

    globalSourceBanner_ = new QLabel(formatImportSourceBanner(QString()), this);
    globalSourceBanner_->setObjectName(QStringLiteral("importGlobalSourceBanner"));
    globalSourceBanner_->setTextFormat(Qt::PlainText);
    globalSourceBanner_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    globalSourceBanner_->setProperty("muted", true);
    root->addWidget(globalSourceBanner_);

    auto *sourceCard = new QFrame(this);
    quesail::ui::styleCardPanel(sourceCard);
    auto *sourceLayout = new QVBoxLayout(sourceCard);
    sourceLayout->setContentsMargins(12, 10, 12, 10);
    sourceLayout->setSpacing(8);

    auto *fileRow = new QHBoxLayout;
    fileRow->setSpacing(8);
    fileRow->addWidget(new QLabel(QStringLiteral("源文件"), sourceCard));
    filePath_ = new quesail::ui::TextInput(sourceCard);
    filePath_->setObjectName(QStringLiteral("importSourcePath"));
    filePath_->setReadOnly(true);
    filePath_->setPlaceholderText(QStringLiteral("请选择 .xlsx、.csv 或 .tsv 文件"));
    fileRow->addWidget(filePath_, 1);
    browseButton_ = new quesail::ui::PushButton(QStringLiteral("选择文件"), sourceCard);
    browseButton_->setObjectName(QStringLiteral("importBrowseButton"));
    fileRow->addWidget(browseButton_);
    sourceLayout->addLayout(fileRow);

    auto *optionsRow = new QHBoxLayout;
    optionsRow->setSpacing(12);
    sheetLabel_ = new QLabel(QStringLiteral("工作表"), sourceCard);
    sheetSelect_ = new quesail::ui::Select(sourceCard);
    sheetSelect_->setObjectName(QStringLiteral("importSheetSelect"));
    sheetSelect_->setMinimumWidth(160);
    optionsRow->addWidget(sheetLabel_);
    optionsRow->addWidget(sheetSelect_);

    delimiterLabel_ = new QLabel(QStringLiteral("分隔符"), sourceCard);
    delimiterSelect_ = new quesail::ui::Select(sourceCard);
    delimiterSelect_->setObjectName(QStringLiteral("importDelimiterSelect"));
    delimiterSelect_->addItem(QStringLiteral("自动"), QStringLiteral("auto"));
    delimiterSelect_->addItem(QStringLiteral("逗号 (,)"), QStringLiteral(","));
    delimiterSelect_->addItem(QStringLiteral("制表符 (Tab)"), QStringLiteral("\t"));
    delimiterSelect_->addItem(QStringLiteral("分号 (;)"), QStringLiteral(";"));
    optionsRow->addWidget(delimiterLabel_);
    optionsRow->addWidget(delimiterSelect_);

    firstRowHeader_ = new quesail::ui::CheckBox(QStringLiteral("首行作为列名"), sourceCard);
    firstRowHeader_->setChecked(true);
    optionsRow->addWidget(firstRowHeader_);

    emptyAsNull_ = new quesail::ui::CheckBox(QStringLiteral("空文本视为 NULL"), sourceCard);
    emptyAsNull_->setChecked(true);
    optionsRow->addWidget(emptyAsNull_);
    commaDecimal_ = new quesail::ui::CheckBox(QStringLiteral("欧式逗号小数 (12,34 → 12.34)"), sourceCard);
    commaDecimal_->setObjectName(QStringLiteral("importCommaDecimalCheck"));
    commaDecimal_->setChecked(false);
    optionsRow->addWidget(commaDecimal_);
    optionsRow->addStretch();
    sourceLayout->addLayout(optionsRow);

    auto *txRow = new QHBoxLayout;
    txRow->setSpacing(14);
    useTransaction_ = new quesail::ui::CheckBox(QStringLiteral("在事务中导入"), sourceCard);
    useTransaction_->setChecked(true);
    txRow->addWidget(useTransaction_);
    stopOnError_ = new quesail::ui::CheckBox(QStringLiteral("遇到错误时停止"), sourceCard);
    stopOnError_->setChecked(true);
    txRow->addWidget(stopOnError_);
    ignoreDuplicates_ = new quesail::ui::CheckBox(QStringLiteral("冲突时忽略重复行"), sourceCard);
    ignoreDuplicates_->setObjectName(QStringLiteral("importIgnoreDuplicatesCheck"));
    ignoreDuplicates_->setChecked(false);
    ignoreDuplicates_->hide();
    txRow->addWidget(new QLabel(QStringLiteral("冲突策略"), sourceCard));
    conflictModeSelect_ = new quesail::ui::Select(sourceCard);
    conflictModeSelect_->setObjectName(QStringLiteral("importConflictModeSelect"));
    conflictModeSelect_->addItem(QStringLiteral("遇到重复报错"), static_cast<int>(ImportConflictMode::FailOnConflict));
    conflictModeSelect_->addItem(QStringLiteral("忽略重复行"), static_cast<int>(ImportConflictMode::IgnoreDuplicates));
    conflictModeSelect_->addItem(QStringLiteral("按主键更新 (Upsert)"), static_cast<int>(ImportConflictMode::UpsertByPrimaryKey));
    txRow->addWidget(conflictModeSelect_);
    txRow->addStretch();
    summaryLabel_ = new QLabel(QStringLiteral("未加载文件"), sourceCard);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    txRow->addWidget(summaryLabel_);
    sourceLayout->addLayout(txRow);
    root->addWidget(sourceCard);

    tabs_ = new QTabWidget(this);

    auto *mappingPage = new QWidget(tabs_);
    auto *mappingLayout = new QVBoxLayout(mappingPage);
    mappingLayout->setContentsMargins(8, 8, 8, 8);
    mappingLayout->setSpacing(6);
    auto *mappingBar = new QHBoxLayout;
    autoMapButton_ = new quesail::ui::PushButton(QStringLiteral("自动匹配"), mappingPage);
    clearMapButton_ = new quesail::ui::PushButton(QStringLiteral("清空映射"), mappingPage);
    mappingBar->addWidget(autoMapButton_);
    mappingBar->addWidget(clearMapButton_);
    mappingBar->addStretch();
    mappingLayout->addLayout(mappingBar);

    mappingModel_ = new ImportMappingModel(tableDef_, mappingPage);
    mappingView_ = new QTableView(mappingPage);
    mappingView_->setObjectName(QStringLiteral("importMappingTable"));
    mappingView_->setModel(mappingModel_);
    mappingView_->setItemDelegateForColumn(2, new MappingTargetDelegate(mappingModel_, mappingView_));
    mappingView_->setAlternatingRowColors(true);
    mappingView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    mappingView_->setEditTriggers(QAbstractItemView::CurrentChanged |
                                  QAbstractItemView::SelectedClicked |
                                  QAbstractItemView::DoubleClicked);
    mappingView_->verticalHeader()->setDefaultSectionSize(26);
    mappingView_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    mappingView_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    mappingView_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    mappingView_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    mappingLayout->addWidget(mappingView_, 1);
    tabs_->addTab(mappingPage, QStringLiteral("字段映射"));

    auto *previewPage = new QWidget(tabs_);
    auto *previewLayout = new QVBoxLayout(previewPage);
    previewLayout->setContentsMargins(8, 8, 8, 8);
    previewModel_ = new ImportPreviewModel(previewPage);
    previewView_ = new QTableView(previewPage);
    previewView_->setObjectName(QStringLiteral("importPreviewTable"));
    previewView_->setModel(previewModel_);
    previewView_->setAlternatingRowColors(true);
    previewView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewView_->verticalHeader()->setDefaultSectionSize(24);
    previewView_->horizontalHeader()->setDefaultSectionSize(140);
    previewLayout->addWidget(previewView_, 1);
    tabs_->addTab(previewPage, QStringLiteral("数据预览"));

    sqlPreviewPage_ = new QWidget(tabs_);
    auto *sqlPreviewLayout = new QVBoxLayout(sqlPreviewPage_);
    sqlPreviewLayout->setContentsMargins(8, 8, 8, 8);
    sqlPreviewLayout->setSpacing(6);
    auto *sqlPreviewBar = new QHBoxLayout;
    copyImportSqlButton_ = new quesail::ui::PushButton(QStringLiteral("复制 SQL"), sqlPreviewPage_);
    copyImportSqlButton_->setObjectName(QStringLiteral("copyImportSqlButton"));
    openImportSqlButton_ = new quesail::ui::PushButton(QStringLiteral("在新建查询中打开"), sqlPreviewPage_);
    openImportSqlButton_->setObjectName(QStringLiteral("openImportSqlButton"));
    sqlPreviewBar->addWidget(copyImportSqlButton_);
    sqlPreviewBar->addWidget(openImportSqlButton_);
    sqlPreviewBar->addStretch();
    sqlPreviewLayout->addLayout(sqlPreviewBar);

    sqlPreviewEdit_ = new QPlainTextEdit(sqlPreviewPage_);
    sqlPreviewEdit_->setObjectName(QStringLiteral("importSqlPreviewEdit"));
    sqlPreviewEdit_->setReadOnly(true);
    sqlPreviewEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    sqlPreviewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreviewLayout->addWidget(sqlPreviewEdit_, 1);
    tabs_->addTab(sqlPreviewPage_, QStringLiteral("SQL 预览"));

    root->addWidget(tabs_, 1);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 0);
    progressBar_->setTextVisible(false);
    progressBar_->hide();
    root->addWidget(progressBar_);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QString(), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    statusLabel_->setWordWrap(true);
    root->addWidget(statusLabel_);

    errorLog_ = new QPlainTextEdit(this);
    errorLog_->setObjectName(QStringLiteral("importErrorLog"));
    errorLog_->setReadOnly(true);
    errorLog_->setMaximumHeight(110);
    errorLog_->hide();
    root->addWidget(errorLog_);

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    stopButton_ = new quesail::ui::PushButton(QStringLiteral("停止"), this);
    stopButton_->setEnabled(false);
    startButton_ = new quesail::ui::PushButton(QStringLiteral("开始导入"), this);
    startButton_->setProperty("primary", true);
    startButton_->setDefault(true);
    closeButton_ = new quesail::ui::PushButton(QStringLiteral("关闭"), this);
    footer->addWidget(stopButton_);
    footer->addWidget(startButton_);
    footer->addWidget(closeButton_);
    root->addLayout(footer);

    connect(browseButton_, &QPushButton::clicked, this, &ImportWizardDialog::chooseFile);
    connect(sheetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { reloadPreview(); });
    connect(delimiterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { reloadPreview(); });
    connect(firstRowHeader_, &QCheckBox::toggled, this, [this](bool) { reloadPreview(); });
    connect(emptyAsNull_, &QCheckBox::toggled, this, [this](bool) { updateSqlPreview(); });
    connect(useTransaction_, &QCheckBox::toggled, this, [this](bool) { updateSqlPreview(); });
    connect(conflictModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const auto mode = static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt());
        {
            const QSignalBlocker blocker(ignoreDuplicates_);
            ignoreDuplicates_->setChecked(mode == ImportConflictMode::IgnoreDuplicates);
        }
        updateSqlPreview();
    });
    connect(ignoreDuplicates_, &QCheckBox::toggled, this, [this](bool checked) {
        const int targetIdx = conflictModeSelect_->findData(
            static_cast<int>(checked ? ImportConflictMode::IgnoreDuplicates : ImportConflictMode::FailOnConflict));
        if (targetIdx >= 0 && conflictModeSelect_->currentIndex() != targetIdx) {
            const QSignalBlocker blocker(conflictModeSelect_);
            conflictModeSelect_->setCurrentIndex(targetIdx);
        }
        updateSqlPreview();
    });
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        if (tabs_->widget(index) == sqlPreviewPage_)
            updateSqlPreview();
    });
    connect(copyImportSqlButton_, &QPushButton::clicked, this, [this] {
        updateSqlPreview();
        const QString sql = sqlPreviewEdit_->toPlainText();
        if (!sql.isEmpty())
            QApplication::clipboard()->setText(sql);
        statusLabel_->setText(QStringLiteral("已复制预览 SQL 到剪贴板"));
    });
    connect(openImportSqlButton_, &QPushButton::clicked, this, [this] {
        updateSqlPreview();
        const QString sql = sqlPreviewEdit_->toPlainText();
        emit openSqlInNewQueryRequested(sql);
        reject();
    });
    connect(autoMapButton_, &QPushButton::clicked, this, [this] {
        mappingModel_->autoMatch();
        updateControls();
    });
    connect(clearMapButton_, &QPushButton::clicked, this, [this] {
        mappingModel_->clearMappings();
        updateControls();
    });
    connect(mappingModel_, &QAbstractItemModel::dataChanged, this, [this] { updateControls(); });
    connect(mappingModel_, &QAbstractItemModel::modelReset, this, [this] { updateControls(); });
    connect(startButton_, &QPushButton::clicked, this, &ImportWizardDialog::startImport);
    connect(stopButton_, &QPushButton::clicked, this, &ImportWizardDialog::stopImport);
    connect(closeButton_, &QPushButton::clicked, this, &ImportWizardDialog::reject);

    updateControls();
}

QString ImportWizardDialog::formatImportSourceBanner(const QString &filePath) {
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("原文件：未选择导入文件");
    const QFileInfo info(trimmed);
    const QString nativePath = QDir::toNativeSeparators(info.absoluteFilePath().isEmpty() ? trimmed : info.absoluteFilePath());
    return quesail::trText(QStringLiteral("原文件：%1 · %2")).arg(info.fileName().isEmpty() ? trimmed : info.fileName(), nativePath);
}

ImportWizardDialog::~ImportWizardDialog() {
    if (previewCancel_)
        previewCancel_->store(true);
    if (importCancel_)
        importCancel_->store(true);
    if (previewThread_) {
        previewThread_->wait();
        delete previewThread_;
        previewThread_ = nullptr;
    }
    if (importThread_) {
        importThread_->wait();
        delete importThread_;
        importThread_ = nullptr;
    }
}

void ImportWizardDialog::reject() {
    if (importing_) {
        stopImport();
        if (importThread_)
            importThread_->wait();
    }
    if (previewCancel_)
        previewCancel_->store(true);
    if (previewThread_)
        previewThread_->wait();
    quesail::ui::Dialog::reject();
}

void ImportWizardDialog::chooseFile() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this,
        QStringLiteral("选择导入文件（可多选 CSV/TSV）"),
        quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("数据文件 (*.xlsx *.csv *.tsv);;Excel 工作簿 (*.xlsx);;CSV 文件 (*.csv);;TSV 文件 (*.tsv);;所有文件 (*)"));
    if (paths.isEmpty())
        return;

    batchSourceFiles_ = paths;
    const QString path = paths.front();
    filePath_->setText(path);
    if (globalSourceBanner_) {
        globalSourceBanner_->setText(formatImportBatchBanner(batchSourceFiles_));
        globalSourceBanner_->setToolTip(QDir::toNativeSeparators(paths.join(QLatin1Char('\n'))));
    }
    isXlsx_ = path.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive);
    {
        const QSignalBlocker blocker(sheetSelect_);
        sheetSelect_->clear();
    }
    errorLog_->clear();
    errorLog_->hide();
    reloadPreview();
}

QString ImportWizardDialog::formatImportBatchBanner(const QStringList &filePaths) {
    if (filePaths.isEmpty())
        return QStringLiteral("当前数据源：尚未选择导入文件");
    if (filePaths.size() == 1)
        return formatImportSourceBanner(filePaths.front());
    const QFileInfo firstInfo(filePaths.front());
    return quesail::trText(QStringLiteral("已选 %1 个文件（首个：%2）"))
        .arg(filePaths.size())
        .arg(firstInfo.fileName());
}

QVector<ImportWizardDialog::CsvParsedCell> ImportWizardDialog::parseCsvLineWithQuotes(const QString &line,
                                                                                        QChar delimiter) {
    QVector<CsvParsedCell> cells;
    QString field;
    bool inQuotes = false;
    bool fieldWasQuoted = false;
    bool atFieldStart = true;

    const int n = line.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = line.at(i);
        if (inQuotes) {
            if (ch == QLatin1Char('"')) {
                if (i + 1 < n && line.at(i + 1) == QLatin1Char('"')) {
                    field.append(QLatin1Char('"'));
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                field.append(ch);
            }
            continue;
        }
        if (atFieldStart && ch == QLatin1Char('"')) {
            inQuotes = true;
            fieldWasQuoted = true;
            atFieldStart = false;
        } else if (ch == delimiter) {
            cells.push_back({field, fieldWasQuoted});
            field.clear();
            fieldWasQuoted = false;
            atFieldStart = true;
        } else if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            break;
        } else {
            field.append(ch);
            atFieldStart = false;
        }
    }
    cells.push_back({field, fieldWasQuoted});
    return cells;
}

QVariant ImportWizardDialog::resolveImportedCellValue(const CsvParsedCell &cell,
                                                      bool unquotedEmptyAsNull,
                                                      bool allEmptyAsNull) {
    if (cell.text.isEmpty()) {
        if (allEmptyAsNull)
            return QVariant{};
        if (unquotedEmptyAsNull && !cell.quoted)
            return QVariant{};
        return QStringLiteral("");
    }
    if (!cell.quoted && cell.text.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0)
        return QVariant{};
    return cell.text;
}

QVariant ImportWizardDialog::normalizeEuropeanDecimal(const QVariant &value,
                                                      const QString &targetColumnType,
                                                      bool enabled) {
    if (!enabled || !value.isValid() || value.isNull())
        return value;
    const QString upperType = targetColumnType.trimmed().section(QLatin1Char('('), 0, 0).trimmed().toUpper();
    const bool numericTarget =
        upperType == QLatin1String("DECIMAL") || upperType == QLatin1String("NUMERIC") ||
        upperType == QLatin1String("NUMBER") || upperType == QLatin1String("FLOAT") ||
        upperType == QLatin1String("DOUBLE") || upperType == QLatin1String("DOUBLE PRECISION") ||
        upperType == QLatin1String("REAL") || upperType == QLatin1String("MONEY");
    if (!numericTarget)
        return value;

    const QString raw = value.toString().trimmed();
    // Accept optional sign, optional dot/space thousands groups, and single decimal comma: e.g. "1.234,56" or "-12,5"
    static const QRegularExpression euRe(
        QStringLiteral("\\A([+-]?(?:\\d{1,3}(?:\\.\\d{3})+|\\d+)),(\\d+)\\z"));
    const auto m = euRe.match(raw);
    if (!m.hasMatch())
        return value;
    QString intPart = m.captured(1);
    intPart.remove(QLatin1Char('.'));
    return intPart + QLatin1Char('.') + m.captured(2);
}

void ImportWizardDialog::reloadPreview() {
    const QString path = filePath_->text().trimmed();
    if (path.isEmpty()) {
        previewLoaded_ = false;
        previewRows_.clear();
        updateControls();
        return;
    }

    if (previewCancel_)
        previewCancel_->store(true);
    if (previewThread_) {
        previewThread_->wait();
        delete previewThread_;
        previewThread_ = nullptr;
    }

    const quint64 generation = ++previewGeneration_;
    loadingPreview_ = true;
    previewLoaded_ = false;
    statusLabel_->setText(QStringLiteral("正在读取文件预览"));
    updateControls();

    const bool isXlsx = isXlsx_;
    const int requestedSheet = qMax(0, sheetSelect_->currentIndex());
    const QString delimKey = delimiterSelect_->currentData().toString();
    const bool firstRowHeader = firstRowHeader_->isChecked();
    auto cancel = quesail::cancellation();
    previewCancel_ = cancel;

    QPointer<ImportWizardDialog> self(this);
    previewThread_ = QThread::create([self, generation, path, isXlsx, requestedSheet, delimKey, firstRowHeader, cancel] {
        LoadedSourcePreview result;
        result.isXlsx = isXlsx;
        try {
            if (isXlsx) {
                const auto preview = quesail::readXlsxPreview(path, requestedSheet, kPreviewMaxRows, kPreviewMaxCols);
                result.sheets = preview.sheets;
                result.selectedSheet = preview.selectedSheet;
                result.totalRowsEstimate = preview.totalRowsEstimate;
                result.truncated = preview.truncated;
                if (firstRowHeader) {
                    result.columns = preview.columns;
                    result.rows = preview.rows;
                } else {
                    QVector<QVariant> firstRow;
                    firstRow.reserve(preview.columns.size());
                    for (const auto &c : preview.columns)
                        firstRow.push_back(c);
                    if (!firstRow.isEmpty()) {
                        result.rows.push_back(firstRow);
                        for (const auto &r : preview.rows) {
                            if (result.rows.size() >= kPreviewMaxRows) {
                                result.truncated = true;
                                break;
                            }
                            result.rows.push_back(r);
                        }
                    }
                    const int colCount = preview.columns.size();
                    for (int c = 0; c < colCount; ++c)
                        result.columns << quesail::trText(QStringLiteral("列 %1")).arg(c + 1);
                }
            } else {
                QChar delimiter = QLatin1Char(',');
                if (delimKey == QLatin1String("auto"))
                    delimiter = detectCsvDelimiter(path);
                else if (!delimKey.isEmpty())
                    delimiter = delimKey.at(0);
                result.detectedDelimiter = delimiter;

                int maxCols = 0;
                bool readHeader = false;
                streamCsvRows(
                    path,
                    delimiter,
                    [&](const QVector<QVariant> &rawRow) {
                        QVector<QVariant> row = rawRow;
                        if (row.size() > kPreviewMaxCols) {
                            row.resize(kPreviewMaxCols);
                            result.truncated = true;
                        }
                        if (firstRowHeader && !readHeader) {
                            readHeader = true;
                            result.columns.reserve(row.size());
                            for (const auto &cell : row)
                                result.columns << cell.toString();
                            maxCols = qMax(maxCols, result.columns.size());
                            return true;
                        }
                        if (result.rows.size() >= kPreviewMaxRows) {
                            result.truncated = true;
                            return false;
                        }
                        maxCols = qMax(maxCols, int(row.size()));
                        result.rows.push_back(std::move(row));
                        return true;
                    },
                    cancel);

                if (maxCols > result.columns.size()) {
                    for (int c = result.columns.size(); c < maxCols; ++c)
                        result.columns << quesail::trText(QStringLiteral("列 %1")).arg(c + 1);
                }
                for (auto &row : result.rows) {
                    if (row.size() < maxCols)
                        row.resize(maxCols);
                }
                result.totalRowsEstimate = int(result.rows.size());
            }
        } catch (const std::exception &e) {
            result.error = QString::fromUtf8(e.what());
        } catch (...) {
            result.error = quesail::trText(QStringLiteral("未知内部异常"));
        }

        if (cancel->load())
            return;
        if (self) {
            QMetaObject::invokeMethod(self, [self, generation, result] {
                if (self)
                    self->applyLoadedPreview(generation, result);
            }, Qt::QueuedConnection);
        }
    });
    previewThread_->start();
}

void ImportWizardDialog::applyLoadedPreview(quint64 generation, const LoadedSourcePreview &preview) {
    if (generation != previewGeneration_)
        return;
    loadingPreview_ = false;

    if (!preview.error.isEmpty()) {
        previewLoaded_ = false;
        previewRows_.clear();
        previewModel_->setPreview({}, {});
        mappingModel_->setSourceColumns({}, {});
        summaryLabel_->setText(QStringLiteral("文件读取失败"));
        quesail::ui::setStatusLabelText(statusLabel_, preview.error, quesail::ui::StatusTone::Error);
        quesail::ui::MessageDialog::warning(this, QStringLiteral("读取文件失败"), preview.error);
        updateControls();
        return;
    }

    if (preview.isXlsx) {
        const QSignalBlocker blocker(sheetSelect_);
        if (sheetSelect_->count() != preview.sheets.size()) {
            sheetSelect_->clear();
            sheetSelect_->addItems(preview.sheets);
        }
        if (preview.selectedSheet >= 0 && preview.selectedSheet < sheetSelect_->count())
            sheetSelect_->setCurrentIndex(preview.selectedSheet);
    }

    previewRows_ = preview.rows;
    previewModel_->setPreview(preview.columns, preview.rows);
    mappingModel_->setSourceColumns(preview.columns, preview.rows);
    previewLoaded_ = !preview.columns.isEmpty();

    const QString countText = preview.truncated
        ? quesail::trText(QStringLiteral("预览前 %1 行 · %2 列（文件已截断预览）"))
              .arg(preview.rows.size())
              .arg(preview.columns.size())
        : quesail::trText(QStringLiteral("共 %1 行 · %2 列"))
              .arg(preview.rows.size())
              .arg(preview.columns.size());
    summaryLabel_->setText(countText);
    statusLabel_->setText(previewLoaded_
                              ? QStringLiteral("请核对字段映射后点击“开始导入”")
                              : QStringLiteral("文件中没有可导入的数据列"));
    updateControls();
}

void ImportWizardDialog::updateControls() {
    const bool busy = importing_ || loadingPreview_;
    sheetLabel_->setVisible(isXlsx_);
    sheetSelect_->setVisible(isXlsx_);
    delimiterLabel_->setVisible(!isXlsx_);
    delimiterSelect_->setVisible(!isXlsx_);

    browseButton_->setEnabled(!importing_);
    sheetSelect_->setEnabled(!busy && isXlsx_ && sheetSelect_->count() > 0);
    delimiterSelect_->setEnabled(!busy && !isXlsx_);
    firstRowHeader_->setEnabled(!busy);
    emptyAsNull_->setEnabled(!importing_);
    useTransaction_->setEnabled(!importing_);
    stopOnError_->setEnabled(!importing_);
    ignoreDuplicates_->setEnabled(!importing_);
    conflictModeSelect_->setEnabled(!importing_);
    autoMapButton_->setEnabled(!importing_ && previewLoaded_);
    clearMapButton_->setEnabled(!importing_ && previewLoaded_);
    mappingView_->setEnabled(!importing_);

    const bool hasMapping = !mappingModel_->activeMappings().isEmpty();
    const bool canUseSqlPreview = !busy && previewLoaded_ && hasMapping && !previewRows_.isEmpty();
    copyImportSqlButton_->setEnabled(canUseSqlPreview);
    openImportSqlButton_->setEnabled(canUseSqlPreview);
    startButton_->setEnabled(!busy && previewLoaded_ && hasMapping);
    stopButton_->setEnabled(importing_);
    closeButton_->setEnabled(!importing_);
    updateSqlPreview();
}

QString ImportWizardDialog::buildInsertPreviewSql(quesail::DatabaseKind kind,
                                                  const QString &schema,
                                                  const QString &table,
                                                  const QStringList &targetColumns,
                                                  const QList<QStringList> &sampleRows,
                                                  bool emptyAsNull,
                                                  bool useTransaction,
                                                  int maxRows,
                                                  bool ignoreDuplicates) {
    return buildInsertPreviewSql(
        kind, schema, table, targetColumns, sampleRows, emptyAsNull, useTransaction, maxRows,
        ignoreDuplicates ? ImportConflictMode::IgnoreDuplicates : ImportConflictMode::FailOnConflict,
        {});
}

QString ImportWizardDialog::buildInsertPreviewSql(quesail::DatabaseKind kind,
                                                  const QString &schema,
                                                  const QString &table,
                                                  const QStringList &targetColumns,
                                                  const QList<QStringList> &sampleRows,
                                                  bool emptyAsNull,
                                                  bool useTransaction,
                                                  int maxRows,
                                                  ImportConflictMode conflictMode,
                                                  const QStringList &primaryKeyColumns) {
    const QString trimmedTable = table.trimmed();
    if (trimmedTable.isEmpty())
        return QStringLiteral("-- 目标表名为空，无法生成 SQL 预览\n");
    if (targetColumns.isEmpty())
        return QStringLiteral("-- 请至少映射一个目标字段以生成 SQL 预览\n");
    if (sampleRows.isEmpty() || maxRows <= 0)
        return QStringLiteral("-- 暂无可预览的数据行\n");

    const QString trimmedSchema = schema.trimmed();
    const QString qualifiedTable = trimmedSchema.isEmpty()
        ? quesail::quoteIdentifier(trimmedTable, kind)
        : quesail::quoteIdentifier(trimmedSchema, kind) + QLatin1Char('.') +
              quesail::quoteIdentifier(trimmedTable, kind);

    const InsertStatementTemplate insertTmpl =
        makeInsertTemplate(kind, qualifiedTable, targetColumns, conflictMode, primaryKeyColumns);

    const int rowCount = qMin(maxRows, int(sampleRows.size()));
    QStringList lines;
    lines.reserve(rowCount + 5);
    if (!insertTmpl.nativeConflictSupported && !insertTmpl.unsupportedReason.isEmpty())
        lines << insertTmpl.unsupportedReason;
    if (sampleRows.size() > maxRows) {
        lines << quesail::trText(QStringLiteral("-- 仅预览前 %1 行（共 %2 行样本数据）"))
                     .arg(maxRows)
                     .arg(sampleRows.size());
    }

    if (useTransaction) {
        lines << (kind == quesail::DatabaseKind::SQLServer
                      ? QStringLiteral("BEGIN TRANSACTION;")
                      : QStringLiteral("BEGIN;"));
    }

    for (int r = 0; r < rowCount; ++r) {
        const QStringList &row = sampleRows.at(r);
        QStringList values;
        values.reserve(targetColumns.size());
        for (int c = 0; c < targetColumns.size(); ++c) {
            const QString cell = c < row.size() ? row.at(c) : QString();
            values << formatPreviewSqlLiteral(cell, kind, emptyAsNull);
        }
        lines << insertTmpl.prefix + values.join(QStringLiteral(", ")) + insertTmpl.suffix + QLatin1Char(';');
    }

    if (useTransaction)
        lines << QStringLiteral("COMMIT;");

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void ImportWizardDialog::updateSqlPreview() {
    if (!sqlPreviewEdit_)
        return;

    QString sql;
    if (!previewLoaded_) {
        sql = QStringLiteral("-- 请先选择文件以生成 SQL 预览\n");
    } else {
        const auto mappings = mappingModel_->activeMappings();
        QStringList targetCols;
        targetCols.reserve(mappings.size());
        for (const auto &m : mappings)
            targetCols << m.targetColumn.name;

        QList<QStringList> sampleRows;
        sampleRows.reserve(previewRows_.size());
        for (const auto &rawRow : previewRows_) {
            QStringList rowValues;
            rowValues.reserve(mappings.size());
            for (const auto &m : mappings) {
                const QVariant cell = rawRow.value(m.sourceIndex);
                if (!cell.isValid() || cell.isNull())
                    rowValues << QString();
                else if (cell.userType() == QMetaType::QByteArray)
                    rowValues << QString::fromLatin1(cell.toByteArray().toHex());
                else
                    rowValues << cell.toString();
            }
            sampleRows.push_back(std::move(rowValues));
        }

        const QString schema = tableNode_.schema.isEmpty() && quesail::isMySqlFamily(profile_.driver)
            ? tableNode_.database
            : tableNode_.schema;
        const auto conflictMode = static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt());
        const QStringList pkCols = mappedPrimaryKeys(tableDef_, mappings);
        sql = buildInsertPreviewSql(
            profile_.driver,
            schema,
            tableNode_.object,
            targetCols,
            sampleRows,
            emptyAsNull_->isChecked(),
            useTransaction_->isChecked(),
            kSqlPreviewMaxRows,
            conflictMode,
            pkCols);
    }

    if (sqlPreviewEdit_->toPlainText() != sql)
        sqlPreviewEdit_->setPlainText(sql);
}

void ImportWizardDialog::startImport() {
    if (importing_ || loadingPreview_ || !previewLoaded_)
        return;
    if (profile_.readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法导入"), QStringLiteral("只读连接不能执行数据导入。"));
        return;
    }

    const auto mappings = mappingModel_->activeMappings();
    if (mappings.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("缺少映射"), QStringLiteral("请至少映射一个目标字段。"));
        return;
    }

    if (importThread_) {
        importThread_->wait();
        delete importThread_;
        importThread_ = nullptr;
    }

    ImportRequest req;
    req.profile = profile_;
    req.tableNode = tableNode_;
    req.filePath = filePath_->text().trimmed();
    req.isXlsx = isXlsx_;
    req.sheetIndex = qMax(0, sheetSelect_->currentIndex());
    const QString delimKey = delimiterSelect_->currentData().toString();
    req.csvDelimiter = delimKey == QLatin1String("auto")
        ? detectCsvDelimiter(req.filePath)
        : (delimKey.isEmpty() ? QLatin1Char(',') : delimKey.at(0));
    req.firstRowHeader = firstRowHeader_->isChecked();
    req.emptyAsNull = emptyAsNull_->isChecked();
    req.commaDecimal = commaDecimal_ && commaDecimal_->isChecked();
    req.useTransaction = useTransaction_->isChecked();
    req.stopOnError = stopOnError_->isChecked();
    req.conflictMode = static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt());
    req.primaryKeyColumns = mappedPrimaryKeys(tableDef_, mappings);
    req.mappings = mappings;
    if (req.conflictMode == ImportConflictMode::UpsertByPrimaryKey) {
        QStringList targetCols;
        for (const auto &m : mappings)
            targetCols << m.targetColumn.name;
        const InsertStatementTemplate checkTmpl = makeInsertTemplate(
            profile_.driver, QStringLiteral("tbl"), targetCols, req.conflictMode, req.primaryKeyColumns);
        if (!checkTmpl.nativeConflictSupported) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("无法按主键更新"),
                req.primaryKeyColumns.isEmpty()
                    ? QStringLiteral("请确保目标表包含主键且已映射至少一个主键字段。")
                    : QStringLiteral("当前数据库方言暂不支持导入向导按主键更新 (Upsert)。"));
            return;
        }
    }

    importing_ = true;
    importedRows_ = 0;
    failedRows_ = 0;
    errorLog_->clear();
    errorLog_->hide();
    progressBar_->setRange(0, 0);
    progressBar_->show();
    statusLabel_->setText(QStringLiteral("正在连接数据库并导入数据"));
    updateControls();

    QStringList filesToImport = batchSourceFiles_;
    if (filesToImport.isEmpty() || filesToImport.front().trimmed() != req.filePath)
        filesToImport = QStringList{req.filePath};

    auto cancel = quesail::cancellation();
    importCancel_ = cancel;

    QPointer<ImportWizardDialog> self(this);
    const auto tracked = quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(req.tableNode.object + QStringLiteral(" · ") + QFileInfo(req.filePath).fileName()), cancel);
    importThread_ = QThread::create([self, req, filesToImport, delimKey, cancel, tracked] {
        qint64 imported = 0;
        qint64 failed = 0;
        QStringList errors;
        QString fatalError;

        auto recordError = [&](qint64 rowNumber, const QString &message) {
            ++failed;
            if (errors.size() < kMaxImportErrors) {
                const QString line = quesail::trText(QStringLiteral("第 %1 行：%2")).arg(rowNumber).arg(message);
                errors << line;
                if (self) {
                    QMetaObject::invokeMethod(self, [self, line] {
                        if (self)
                            self->appendLogLine(line);
                    }, Qt::QueuedConnection);
                }
            }
        };

        try {
            auto targetProfile = quesail::scopeDatabase(req.profile, req.tableNode);
            targetProfile.advanced.initialSql.clear();
            auto db = quesail::connectDatabase(targetProfile);

            const QString tableSql = quesail::tableQualifiedName(req.profile, req.tableNode);
            QStringList targetCols;
            targetCols.reserve(req.mappings.size());
            for (const auto &m : req.mappings)
                targetCols << m.targetColumn.name;
            const InsertStatementTemplate insertTmpl =
                makeInsertTemplate(req.profile.driver, tableSql, targetCols, req.conflictMode, req.primaryKeyColumns);

            bool useFallbackLiterals = false;
            auto executeRow = [&](const QVector<QVariant> &rawRow) {
                if (cancel->load())
                    throw std::runtime_error("导入已停止");

                QVector<QVariant> args;
                args.reserve(req.mappings.size());
                QStringList placeholders;
                placeholders.reserve(req.mappings.size());

                for (const auto &m : req.mappings) {
                    const QVariant val = ImportWizardDialog::normalizeEuropeanDecimal(
                        normalizeImportValue(rawRow.value(m.sourceIndex), req.emptyAsNull),
                        m.targetColumn.type, req.commaDecimal);
                    if (useFallbackLiterals) {
                        placeholders << quotedFallbackLiteral(val, req.profile.driver);
                    } else {
                        placeholders << quesail::bindDataColumn(args, val, req.profile.driver, m.targetColumn);
                    }
                }
                const QString sql = insertTmpl.prefix + placeholders.join(QStringLiteral(", ")) + insertTmpl.suffix;

                if (useFallbackLiterals) {
                    const auto res = db->execute(sql, {1, 1024 * 1024, 65536}, cancel);
                    if (res.cancelled)
                        throw std::runtime_error("导入已停止");
                    if (!res.error.isEmpty())
                        throw std::runtime_error(res.error.toStdString());
                    return;
                }

                try {
                    const auto res = db->executeBound(sql, args, {1, 1024 * 1024, 65536}, cancel);
                    if (res.cancelled)
                        throw std::runtime_error("导入已停止");
                    if (!res.error.isEmpty())
                        throw std::runtime_error(res.error.toStdString());
                } catch (const std::exception &e) {
                    const QString msg = QString::fromUtf8(e.what());
                    if (msg.contains(QStringLiteral("尚未实现参数绑定"))) {
                        useFallbackLiterals = true;
                        QStringList literalVals;
                        literalVals.reserve(req.mappings.size());
                        for (const auto &m : req.mappings) {
                            const QVariant val = ImportWizardDialog::normalizeEuropeanDecimal(
                                normalizeImportValue(rawRow.value(m.sourceIndex), req.emptyAsNull),
                                m.targetColumn.type, req.commaDecimal);
                            literalVals << quotedFallbackLiteral(val, req.profile.driver);
                        }
                        const QString fallbackSql = insertTmpl.prefix + literalVals.join(QStringLiteral(", ")) + insertTmpl.suffix;
                        const auto res = db->execute(fallbackSql, {1, 1024 * 1024, 65536}, cancel);
                        if (res.cancelled)
                            throw std::runtime_error("导入已停止");
                        if (!res.error.isEmpty())
                            throw std::runtime_error(res.error.toStdString());
                    } else {
                        throw;
                    }
                }
            };

            auto runTx = [&](quesail::TransactionAction action) {
                const auto res = db->transaction(action, action == quesail::TransactionAction::Rollback
                                                             ? quesail::cancellation()
                                                             : cancel);
                if (res.cancelled && action != quesail::TransactionAction::Rollback)
                    throw std::runtime_error("导入已停止");
                if (!res.error.isEmpty())
                    throw std::runtime_error(res.error.toStdString());
            };

            bool outerTxOpen = false;
            if (req.useTransaction && req.stopOnError) {
                runTx(quesail::TransactionAction::Begin);
                outerTxOpen = true;
            }

            struct PendingRow {
                qint64 rowNumber = 0;
                QVector<QVariant> values;
            };
            QVector<PendingRow> batch;
            batch.reserve(kImportBatchSize);
            bool stoppedEarly = false;

            auto reportProgress = [&] {
                if (self) {
                    QMetaObject::invokeMethod(self, [self, imported, failed] {
                        if (self) {
                            self->statusLabel_->setText(
                                quesail::trText(QStringLiteral("已导入 %1 行，失败 %2 行")).arg(imported).arg(failed));
                        }
                    }, Qt::QueuedConnection);
                }
            };

            auto flushBatch = [&]() -> bool {
                if (batch.isEmpty())
                    return true;
                if (cancel->load())
                    return false;

                if (req.stopOnError) {
                    for (const auto &item : batch) {
                        if (cancel->load())
                            return false;
                        try {
                            executeRow(item.values);
                            ++imported;
                        } catch (const std::exception &e) {
                            recordError(item.rowNumber, QString::fromUtf8(e.what()));
                            fatalError = quesail::trText(QStringLiteral("第 %1 行导入失败：%2"))
                                             .arg(item.rowNumber)
                                             .arg(QString::fromUtf8(e.what()));
                            stoppedEarly = true;
                            batch.clear();
                            return false;
                        }
                    }
                    batch.clear();
                    reportProgress();
                    return true;
                }

                if (req.useTransaction) {
                    bool batchTxOpen = false;
                    bool batchOk = true;
                    try {
                        runTx(quesail::TransactionAction::Begin);
                        batchTxOpen = true;
                        for (const auto &item : batch) {
                            if (cancel->load()) {
                                batchOk = false;
                                break;
                            }
                            executeRow(item.values);
                        }
                        if (batchOk) {
                            runTx(quesail::TransactionAction::Commit);
                            batchTxOpen = false;
                            imported += batch.size();
                            batch.clear();
                            reportProgress();
                            return true;
                        }
                    } catch (const std::exception &) {
                        batchOk = false;
                    }
                    if (batchTxOpen) {
                        try {
                            runTx(quesail::TransactionAction::Rollback);
                        } catch (...) {
                        }
                    }
                    if (cancel->load()) {
                        batch.clear();
                        return false;
                    }
                }

                for (const auto &item : batch) {
                    if (cancel->load()) {
                        batch.clear();
                        return false;
                    }
                    try {
                        executeRow(item.values);
                        ++imported;
                    } catch (const std::exception &e) {
                        recordError(item.rowNumber, QString::fromUtf8(e.what()));
                    }
                }
                batch.clear();
                reportProgress();
                return true;
            };

            for (int fi = 0; fi < filesToImport.size(); ++fi) {
                if (stoppedEarly || cancel->load())
                    break;
                const QString currentPath = filesToImport.at(fi).trimmed();
                if (currentPath.isEmpty())
                    continue;
                if (filesToImport.size() > 1 && self) {
                    const QString fileMsg = quesail::trText(QStringLiteral("正在导入第 %1/%2 个文件：%3")).arg(fi + 1).arg(filesToImport.size()).arg(QFileInfo(currentPath).fileName());
                    QMetaObject::invokeMethod(self, [self, fileMsg] { if (self) self->statusLabel_->setText(fileMsg); }, Qt::QueuedConnection);
                }

                qint64 rawIndex = 0;
                auto onRow = [&](const QVector<QVariant> &rawRow) -> bool {
                    if (cancel->load())
                        return false;
                    ++rawIndex;
                    if (req.firstRowHeader && rawIndex == 1)
                        return true;
                    batch.push_back({rawIndex, rawRow});
                    if (batch.size() >= kImportBatchSize) {
                        const bool ok = flushBatch();
                        tracked->reportProgress({imported, 0, quesail::TaskUnit::Rows, req.tableNode.object});
                        return ok;
                    }
                    return true;
                };

                const bool fileIsXlsx = currentPath.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive);
                if (fileIsXlsx) {
                    quesail::streamXlsxRows(currentPath, req.sheetIndex, onRow, cancel);
                } else {
                    const QChar fileDelim = delimKey == QLatin1String("auto")
                        ? detectCsvDelimiter(currentPath)
                        : (delimKey.isEmpty() ? QLatin1Char(',') : delimKey.at(0));
                    streamCsvRows(currentPath, fileDelim, onRow, cancel);
                }

                if (!stoppedEarly && !cancel->load())
                    flushBatch();
            }

            if (outerTxOpen) {
                if (stoppedEarly || cancel->load()) {
                    try {
                        runTx(quesail::TransactionAction::Rollback);
                    } catch (...) {
                    }
                    if (stoppedEarly)
                        imported = 0;
                } else {
                    runTx(quesail::TransactionAction::Commit);
                }
            }
        } catch (const std::exception &e) {
            if (!cancel->load())
                fatalError = QString::fromUtf8(e.what());
        } catch (...) {
            if (!cancel->load())
                fatalError = quesail::trText(QStringLiteral("未知内部异常"));
        }

        const bool cancelled = cancel->load();
        tracked->finish({quesail::trText(QStringLiteral("成功 %1 行，失败 %2 行")).arg(imported).arg(failed), fatalError, {}, {}, cancelled, {}});
        if (self) QMetaObject::invokeMethod(self, [self, imported, failed, errors, cancelled, fatalError] {
            if (self) self->finishImport(imported, failed, errors, cancelled, fatalError);
        }, Qt::QueuedConnection);
    });
    importThread_->start();
}

void ImportWizardDialog::stopImport() {
    if (importCancel_)
        importCancel_->store(true);
    stopButton_->setEnabled(false);
    statusLabel_->setText(QStringLiteral("正在停止导入"));
}

void ImportWizardDialog::appendLogLine(const QString &line) {
    if (errorLog_->isHidden())
        errorLog_->show();
    errorLog_->appendPlainText(line);
}

void ImportWizardDialog::finishImport(qint64 imported,
                                      qint64 failed,
                                      const QStringList &errors,
                                      bool cancelled,
                                      const QString &fatalError) {
    importing_ = false;
    importedRows_ = imported;
    failedRows_ = failed;
    progressBar_->hide();

    if (!errors.isEmpty() && errorLog_->toPlainText().isEmpty()) {
        errorLog_->setPlainText(errors.join(QLatin1Char('\n')));
        errorLog_->show();
    }
    if (failed > kMaxImportErrors) {
        appendLogLine(quesail::trText(QStringLiteral("其余 %1 条错误已省略（仅显示前 %2 条）"))
                          .arg(failed - kMaxImportErrors)
                          .arg(kMaxImportErrors));
    }

    if (cancelled) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("导入已停止：已导入 %1 行，失败 %2 行")).arg(imported).arg(failed), quesail::ui::StatusTone::Warning);
    } else if (!fatalError.isEmpty()) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("导入未完成：%1")).arg(fatalError), quesail::ui::StatusTone::Error);
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"), fatalError);
    } else if (failed > 0) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("导入完成：成功 %1 行，失败 %2 行")).arg(imported).arg(failed), quesail::ui::StatusTone::Warning);
        quesail::ui::MessageDialog::information(
            this,
            QStringLiteral("导入完成"),
            quesail::trText(QStringLiteral("成功导入 %1 行，%2 行失败，详情请查看错误列表。")).arg(imported).arg(failed));
    } else {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("导入完成：共导入 %1 行")).arg(imported), quesail::ui::StatusTone::Success);
        quesail::ui::MessageDialog::information(
            this,
            QStringLiteral("导入完成"),
            quesail::trText(QStringLiteral("已成功导入 %1 行数据。")).arg(imported));
    }
    updateControls();
}

ImportWizardDialog::CsvNewTablePlan ImportWizardDialog::planCsvNewTableImport(
    quesail::DatabaseKind kind,
    const QString &schema,
    const QString &csvFilePath,
    const QString &customTableName,
    const QStringList &headers,
    const QList<QStringList> &sampleRows) {
    CsvNewTablePlan plan;
    QString rawName = customTableName.trimmed();
    if (rawName.isEmpty() && !csvFilePath.trimmed().isEmpty())
        rawName = QFileInfo(csvFilePath.trimmed()).completeBaseName().trimmed();
    QString sanitized;
    sanitized.reserve(rawName.size());
    for (QChar ch : rawName) {
        if (ch.isPrint() && !ch.isSpace() && ch != QLatin1Char(';') && ch != QLatin1Char('\0'))
            sanitized.append(ch);
        else if (ch.isSpace() || ch == QLatin1Char('-'))
            sanitized.append(QLatin1Char('_'));
    }
    sanitized = sanitized.trimmed();
    if (sanitized.isEmpty()) {
        plan.error = QStringLiteral("请指定有效的目标新建表名。");
        return plan;
    }
    if (headers.isEmpty()) {
        plan.error = QStringLiteral("CSV 至少需要一列标题才能生成建表 DDL。");
        return plan;
    }

    static const QRegularExpression intRe(QStringLiteral(R"(^[+-]?\d{1,18}$)"));
    static const QRegularExpression floatRe(QStringLiteral(R"(^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$)"));
    static const QRegularExpression dateRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}$)"));
    static const QRegularExpression tsRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:?\d{2})?$)"));

    auto inferTypeForColumn = [&](int colIdx) -> QString {
        bool sawNonEmpty = false;
        bool allBool = true;
        bool allInt = true;
        bool allFloat = true;
        bool allDate = true;
        bool allTimestamp = true;
        int maxLen = 0;

        for (const QStringList &row : sampleRows) {
            const QString cell = row.value(colIdx).trimmed();
            if (cell.isEmpty())
                continue;
            sawNonEmpty = true;
            maxLen = qMax(maxLen, cell.size());
            const QString lower = cell.toLower();
            if (lower != QLatin1String("true") && lower != QLatin1String("false"))
                allBool = false;
            if (!intRe.match(cell).hasMatch())
                allInt = false;
            if (!floatRe.match(cell).hasMatch())
                allFloat = false;
            if (!dateRe.match(cell).hasMatch())
                allDate = false;
            if (!tsRe.match(cell).hasMatch() && !dateRe.match(cell).hasMatch())
                allTimestamp = false;
        }

        const bool sqliteLike = (kind == quesail::DatabaseKind::SQLite);
        const bool mysqlLike = quesail::isMySqlFamily(kind);
        const bool mssql = (kind == quesail::DatabaseKind::SQLServer);

        if (!sawNonEmpty)
            return mysqlLike ? QStringLiteral("VARCHAR(255)")
                             : (mssql ? QStringLiteral("NVARCHAR(255)") : QStringLiteral("TEXT"));
        if (allBool)
            return mssql ? QStringLiteral("BIT") : (sqliteLike ? QStringLiteral("INTEGER") : QStringLiteral("BOOLEAN"));
        if (allInt)
            return sqliteLike ? QStringLiteral("INTEGER") : QStringLiteral("BIGINT");
        if (allFloat)
            return sqliteLike ? QStringLiteral("REAL")
                              : (mysqlLike ? QStringLiteral("DOUBLE")
                                           : (mssql ? QStringLiteral("FLOAT") : QStringLiteral("DOUBLE PRECISION")));
        if (allDate)
            return sqliteLike ? QStringLiteral("TEXT") : QStringLiteral("DATE");
        if (allTimestamp)
            return sqliteLike ? QStringLiteral("TEXT")
                              : (mssql ? QStringLiteral("DATETIME2") : QStringLiteral("TIMESTAMP"));
        if (mysqlLike)
            return maxLen <= 255 ? QStringLiteral("VARCHAR(255)") : QStringLiteral("TEXT");
        if (mssql)
            return maxLen <= 255 ? QStringLiteral("NVARCHAR(255)") : QStringLiteral("NVARCHAR(MAX)");
        return QStringLiteral("TEXT");
    };

    QSet<QString> usedLowerCols;
    QStringList defs;
    defs.reserve(headers.size());
    for (int i = 0; i < headers.size(); ++i) {
        QString col = headers.at(i).trimmed();
        if (col.isEmpty())
            col = QStringLiteral("col_%1").arg(i + 1);
        QString uniqueCol = col;
        int suffix = 2;
        while (usedLowerCols.contains(uniqueCol.toLower())) {
            uniqueCol = QStringLiteral("%1_%2").arg(col).arg(suffix++);
        }
        usedLowerCols.insert(uniqueCol.toLower());
        const QString colType = inferTypeForColumn(i);
        plan.columnNames << uniqueCol;
        plan.columnTypes << colType;
        defs << QStringLiteral("  %1 %2").arg(quesail::quoteIdentifier(uniqueCol, kind), colType);
    }

    const QString qualifiedTable = schema.trimmed().isEmpty()
        ? quesail::quoteIdentifier(sanitized, kind)
        : quesail::quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') +
              quesail::quoteIdentifier(sanitized, kind);

    plan.valid = true;
    plan.tableName = sanitized;
    plan.createTableSql = QStringLiteral("CREATE TABLE %1 (\n%2\n);")
                              .arg(qualifiedTable, defs.join(QStringLiteral(",\n")));
    return plan;
}
