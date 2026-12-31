// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/database.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/types.hpp"

#include <sqlite3.h>

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>

namespace {

void copyUtf8(const QString &text, char *buf, size_t cap) {
    if (!buf || cap == 0)
        return;
    const QByteArray utf8 = text.toUtf8();
    const size_t n = std::min<size_t>(size_t(utf8.size()), cap - 1);
    std::memcpy(buf, utf8.constData(), n);
    buf[n] = '\0';
}

class SampleSqlitePluginDb final : public quesail::Database {
public:
    explicit SampleSqlitePluginDb(const quesail::ConnectionProfile &profile) {
        const QByteArray path = profile.database.isEmpty()
            ? QByteArray(":memory:")
            : profile.database.toUtf8();
        const int flags = profile.readOnly
            ? SQLITE_OPEN_READONLY
            : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        if (sqlite3_open_v2(path.constData(), &db_, flags, nullptr) != SQLITE_OK) {
            const QString msg = db_ ? QString::fromUtf8(sqlite3_errmsg(db_))
                                    : QStringLiteral("sqlite3_open_v2 failed");
            if (db_) {
                sqlite3_close(db_);
                db_ = nullptr;
            }
            throw std::runtime_error(msg.toUtf8().constData());
        }
    }

    ~SampleSqlitePluginDb() override {
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    quesail::QueryResult execute(const QString &sql,
                                 quesail::QueryLimits limits,
                                 const quesail::Cancellation &cancel) override {
        quesail::QueryResult res;
        if (cancel && cancel->load()) {
            res.cancelled = true;
            return res;
        }
        const QByteArray utf8 = sql.toUtf8();
        sqlite3_stmt *stmt = nullptr;
        const int rc = sqlite3_prepare_v2(db_, utf8.constData(), int(utf8.size()), &stmt, nullptr);
        if (rc != SQLITE_OK) {
            res.error = QString::fromUtf8(sqlite3_errmsg(db_));
            return res;
        }
        struct StmtGuard {
            sqlite3_stmt *s = nullptr;
            ~StmtGuard() {
                if (s)
                    sqlite3_finalize(s);
            }
        } guard{stmt};

        const int colCount = sqlite3_column_count(stmt);
        for (int c = 0; c < colCount; ++c) {
            const char *name = sqlite3_column_name(stmt, c);
            res.columns.push_back(QString::fromUtf8(name ? name : ""));
        }

        const bool enforce = limits.isValid();
        while (true) {
            if (cancel && cancel->load()) {
                res.cancelled = true;
                break;
            }
            const int step = sqlite3_step(stmt);
            if (step == SQLITE_DONE)
                break;
            if (step != SQLITE_ROW) {
                res.error = QString::fromUtf8(sqlite3_errmsg(db_));
                break;
            }
            if (enforce && int(res.rows.size()) >= limits.maxRows) {
                res.truncated = true;
                break;
            }
            QVector<QVariant> row;
            row.reserve(colCount);
            qint64 bytes = 64 + qint64(colCount) * 48;
            for (int c = 0; c < colCount; ++c) {
                const int type = sqlite3_column_type(stmt, c);
                if (type == SQLITE_NULL) {
                    row.push_back(QVariant());
                } else if (type == SQLITE_INTEGER) {
                    row.push_back(QVariant(qint64(sqlite3_column_int64(stmt, c))));
                } else if (type == SQLITE_FLOAT) {
                    row.push_back(QVariant(sqlite3_column_double(stmt, c)));
                } else if (type == SQLITE_BLOB) {
                    const void *ptr = sqlite3_column_blob(stmt, c);
                    const int len = sqlite3_column_bytes(stmt, c);
                    const QByteArray blob(ptr ? static_cast<const char *>(ptr) : "", len);
                    bytes += blob.size();
                    row.push_back(QVariant(blob));
                } else {
                    const unsigned char *txt = sqlite3_column_text(stmt, c);
                    const int len = sqlite3_column_bytes(stmt, c);
                    const QString str = QString::fromUtf8(reinterpret_cast<const char *>(txt ? txt : reinterpret_cast<const unsigned char *>("")), len);
                    bytes += qint64(str.size()) * 2;
                    row.push_back(QVariant(str));
                }
            }
            if (enforce && res.cachedBytes + bytes > limits.maxBytes) {
                res.truncated = true;
                break;
            }
            res.cachedBytes += bytes;
            res.rows.push_back(std::move(row));
        }

        if (colCount == 0 && res.error.isEmpty())
            res.affectedRows = sqlite3_changes64(db_);
        return res;
    }

    QStringList tables() override {
        const auto res = execute(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name"),
            quesail::QueryLimits{},
            quesail::cancellation());
        QStringList out;
        for (const auto &row : res.rows) {
            if (!row.isEmpty())
                out.push_back(row.at(0).toString());
        }
        return out;
    }

    QString serverVersion() override {
        return QStringLiteral("sqlite-plugin-%1").arg(QString::fromUtf8(sqlite3_libversion()));
    }

    bool healthy() const override { return db_ != nullptr; }

private:
    sqlite3 *db_ = nullptr;
};

const char *const kSupportedDrivers[] = {"sqlite"};

void *sampleCreateDatabase(const void *profilePtr, char *errorBuf, size_t errorBufSize) {
    if (!profilePtr) {
        copyUtf8(QStringLiteral("Null ConnectionProfile pointer"), errorBuf, errorBufSize);
        return nullptr;
    }
    try {
        const auto *profile = static_cast<const quesail::ConnectionProfile *>(profilePtr);
        return new SampleSqlitePluginDb(*profile);
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return nullptr;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown error opening SQLite sample plugin"), errorBuf, errorBufSize);
        return nullptr;
    }
}

void sampleDestroyDatabase(void *dbInstance) {
    delete static_cast<quesail::Database *>(dbInstance);
}

int sampleInvokeHook(const char *hookName,
                     const void *,
                     char *outBuf,
                     size_t outBufSize,
                     char *,
                     size_t) {
    if (hookName && std::strcmp(hookName, "isAvailable") == 0) {
        copyUtf8(QStringLiteral("1"), outBuf, outBufSize);
        return 1;
    }
    return 0;
}

const QuesailDriverPluginDescriptor kDescriptor = {
    QUESAIL_DRIVER_PLUGIN_ABI_VERSION,
    uint32_t(sizeof(QuesailDriverPluginDescriptor)),
    "quesail.driver.sqlite.sample",
    "SQLite Sample C ABI Plugin",
    "1.0.0",
    kSupportedDrivers,
    sizeof(kSupportedDrivers) / sizeof(kSupportedDrivers[0]),
    &sampleCreateDatabase,
    &sampleDestroyDatabase,
    &sampleInvokeHook,
};

} // namespace

QUESAIL_DRIVER_PLUGIN_EXPORT const QuesailDriverPluginDescriptor *quesail_driver_plugin_entry_v1() {
    return &kDescriptor;
}
