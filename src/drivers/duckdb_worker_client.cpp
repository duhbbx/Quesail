#include "quesail/database.hpp"
#include "quesail/json_integer.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

namespace quesail {
namespace {
using native::WorkerProcessSession;
using native::fail;

class DuckDbWorkerDatabase final : public Database {
    WorkerProcessSession worker_{DriverPackage::DuckDbWorker, QStringLiteral("DuckDB")};
    QString version_;
    bool active_ = false;
    int readTimeoutMs_ = 60000;

public:
    explicit DuckDbWorkerDatabase(const ConnectionProfile &profile)
        : readTimeoutMs_(1000 * qBound(1, profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 60, 600)) {
        const auto dbPath = profile.database.trimmed();
        const bool isMemory = dbPath == QStringLiteral(":memory:");
        const QString resolved = isMemory ? dbPath : QFileInfo(dbPath).canonicalFilePath();
        if (resolved.isEmpty())
            fail("请选择已存在的 DuckDB 文件");
        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 60);
        const QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("database"), resolved},
            {QStringLiteral("readOnly"), profile.readOnly},
        };
        worker_.start(openReq, connectMs + 3000, &version_);
    }

    bool healthy() const override { return worker_.running(); }
    QString serverVersion() override { return version_; }
    TransactionState transactionState() const override {
        return active_ ? TransactionState::Active : TransactionState::Idle;
    }
    QStringList tables() override { return {}; }

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString &text, const QVector<QVariant> &args, QueryLimits limits,
                             const Cancellation &cancel) override {
        native::validate(text, sql::Dialect::PostgreSQL, definitionMode_);
        native::Collector collector(limits);
        auto &out = collector.result;
        if (cancel && cancel->load()) {
            out.cancelled = true;
            return out;
        }
        QJsonArray encodedArgs;
        for (const auto &v : args)
            encodedArgs.append(WorkerProcessSession::encodeVariant(v));
        try {
            const QJsonObject req{
                {QStringLiteral("operation"), QStringLiteral("query")},
                {QStringLiteral("query"), text},
                {QStringLiteral("params"), encodedArgs},
                {QStringLiteral("maxRows"), limits.maxRows},
                {QStringLiteral("maxCell"), limits.maxCellBytes},
                {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 16 * 1024 * 1024))},
            };
            const auto reply = worker_.request(req, cancel, readTimeoutMs_ + 3000);
            out.error = reply.value(QStringLiteral("error")).toString();
            if (!out.error.isEmpty())
                return out;
            const auto command = text.simplified().section(' ', 0, 0).remove(';').toUpper();
            if (command == QStringLiteral("BEGIN") || command == QStringLiteral("START"))
                active_ = true;
            else if (command == QStringLiteral("COMMIT") || command == QStringLiteral("ROLLBACK") || command == QStringLiteral("END"))
                active_ = false;
            out.affectedRows = jsonInteger(reply.value(QStringLiteral("affectedRows")), 0);
            const auto cols = reply.value(QStringLiteral("columns")).toArray();
            const auto types = reply.value(QStringLiteral("types")).toArray();
            for (int i = 0; i < cols.size(); ++i) {
                out.columns << cols.at(i).toString();
                if (i < types.size())
                    out.columnTypes << types.at(i).toString();
            }
            for (const auto &entry : reply.value(QStringLiteral("rows")).toArray()) {
                if (cancel && cancel->load()) {
                    out.cancelled = true;
                    break;
                }
                const auto cells = entry.toArray();
                if (cells.size() != out.columns.size())
                    fail("DuckDB 工作进程返回了无效的行");
                QVector<QVariant> row;
                row.reserve(cells.size());
                for (const auto &cell : cells)
                    row << WorkerProcessSession::decodeCell(cell, QStringLiteral("DuckDB"));
                if (!collector.add(std::move(row)))
                    break;
            }
            out.truncated |= reply.value(QStringLiteral("truncated")).toBool();
            out.cellTruncated |= reply.value(QStringLiteral("cellTruncated")).toBool();
        } catch (const std::exception &err) {
            if (cancel && cancel->load())
                out.cancelled = true;
            else
                out.error = QString::fromUtf8(err.what());
        }
        out.cancelled |= (cancel && cancel->load());
        return out;
    }
};
} // namespace

void createDuckDbFileWorker(const QString &absPath, int connectTimeoutSec, const Cancellation &cancel,
                            const QStringList &initSql) {
    const QString resolved = QFileInfo(absPath).absoluteFilePath();
    if (resolved.isEmpty())
        fail("DuckDB 数据库文件路径无效");
    WorkerProcessSession worker(DriverPackage::DuckDbWorker, QStringLiteral("DuckDB"));
    const int connectMs = 1000 * qBound(1, connectTimeoutSec > 0 ? connectTimeoutSec : 10, 60);
    QString version;
    const QJsonObject openReq{
        {QStringLiteral("operation"), QStringLiteral("open")},
        {QStringLiteral("database"), resolved},
        {QStringLiteral("readOnly"), false},
    };
    worker.start(openReq, connectMs + 3000, &version);
    auto runInit = [&](const QString &sql) {
        const QJsonObject queryReq{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("query"), sql},
            {QStringLiteral("params"), QJsonArray{}},
            {QStringLiteral("maxRows"), 16},
            {QStringLiteral("maxCell"), 1024},
            {QStringLiteral("maxBytes"), 65536},
        };
        const auto reply = worker.request(queryReq, cancel, connectMs + 30000);
        const QString err = reply.value(QStringLiteral("error")).toString();
        if (!err.isEmpty())
            fail(err);
    };
    for (const QString &stmt : initSql) {
        if (!stmt.trimmed().isEmpty())
            runInit(stmt);
    }
    runInit(QStringLiteral("CHECKPOINT;"));
    if (!QFileInfo(resolved).isFile())
        fail("未能生成 DuckDB 数据库文件");
}

std::unique_ptr<Database> connectDuckDbWorker(const ConnectionProfile &profile) {
    return std::make_unique<DuckDbWorkerDatabase>(profile);
}
} // namespace quesail
