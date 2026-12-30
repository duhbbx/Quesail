#include "quesail/database.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/local_file_analytics.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"
#include "../core/duckdb_connection_options.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <cstdint>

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
        const auto &opt = profile.duckdb;
        const auto dbPath = profile.database.trimmed();
        const bool isMd = opt.motherDuck || isMotherDuckConnectionTarget(dbPath) ||
                          dbPath.startsWith(QLatin1String("motherduck:"), Qt::CaseInsensitive);
        const bool isMemory = opt.inMemory || dbPath == QStringLiteral(":memory:");
        const bool isEncrypted = opt.encrypted;
        if (isMemory && isMd)
            fail("内存数据库不能同时启用 MotherDuck 云端模式");
        if (isEncrypted && isMd)
            fail("MotherDuck 云端连接不支持本地文件加密");
        if (isEncrypted && isMemory)
            fail("内存数据库不支持文件加密");
        if (isEncrypted && profile.password.isEmpty())
            fail("请输入 DuckDB 加密密钥");
        QString resolved;
        if (isMd) {
            resolved = effectiveDuckDbTarget(profile);
        } else if (isMemory) {
            resolved = QStringLiteral(":memory:");
        } else {
            resolved = QFileInfo(dbPath).canonicalFilePath();
            if (resolved.isEmpty())
                fail("请选择已存在的 DuckDB 文件");
        }
        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 60);
        QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("database"), resolved},
            {QStringLiteral("readOnly"), !isMemory && profile.readOnly},
            {QStringLiteral("motherDuck"), isMd},
            {QStringLiteral("encrypted"), isEncrypted},
            {QStringLiteral("memoryLimit"), opt.memoryLimit.trimmed()},
            {QStringLiteral("threads"), opt.threads},
            {QStringLiteral("tempDirectory"), opt.tempDirectory.trimmed()},
            {QStringLiteral("preserveInsertionOrder"), opt.preserveInsertionOrder},
            {QStringLiteral("autoLoadExtensions"), isMd || opt.autoLoadExtensions},
            {QStringLiteral("autoInstallExtensions"), isMd || opt.autoInstallExtensions},
            {QStringLiteral("allowUnsignedExtensions"), opt.allowUnsignedExtensions},
            {QStringLiteral("bootstrapSql"), QJsonArray::fromStringList(buildDuckDbSessionBootstrapSql(profile))},
        };
        if (isMd && !profile.password.isEmpty())
            openReq.insert(QStringLiteral("motherDuckToken"), profile.password);
        if (isEncrypted)
            openReq.insert(QStringLiteral("encryptionKey"), profile.password);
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
            const bool canSoftCancel = worker_.hasCapability(QStringLiteral("soft_cancel"));
            const auto progCb = worker_.hasCapability(QStringLiteral("progress")) ? progress_ : Database::Progress{};
            const auto reply = worker_.request(req, cancel, readTimeoutMs_ + 3000, canSoftCancel, progCb);
            out.cancelled |= reply.value(QStringLiteral("cancelled")).toBool();
            if (out.cancelled)
                return out;
            out.error = reply.value(QStringLiteral("error")).toString();
            if (!out.error.isEmpty())
                return out;
            const auto bytes = text.toUtf8();
            const std::string_view sqlView(bytes.constData(), std::size_t(bytes.size()));
            QString command;
            const auto lexed = sql::lex(sqlView, sql::Dialect::PostgreSQL);
            for (const auto &tok : lexed.tokens) {
                if (tok.kind == sql::TokenKind::Comment) continue;
                if (tok.kind == sql::TokenKind::Word) {
                    command = QString::fromUtf8(bytes.constData() + tok.begin, int(tok.end - tok.begin)).toUpper();
                }
                break;
            }
            if (command == QLatin1String("BEGIN") || command == QLatin1String("START"))
                active_ = true;
            else if (command == QLatin1String("COMMIT") || command == QLatin1String("ROLLBACK") ||
                     command == QLatin1String("ABORT") || command == QLatin1String("END"))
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
