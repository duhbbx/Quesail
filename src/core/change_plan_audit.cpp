// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/change_plan_audit.hpp"
#include "quesail/local_store.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>

namespace quesail {

namespace {

constexpr int kMaxAuditEntries = 500;
const QString kAuditStoreKey = QStringLiteral("change_plan_audit/v1");

ChangePlanVerdict verdictFromKey(const QString &key) {
    if (key == QLatin1String("ready"))
        return ChangePlanVerdict::Ready;
    if (key == QLatin1String("needs_approval"))
        return ChangePlanVerdict::NeedsApproval;
    return ChangePlanVerdict::Blocked;
}

CapabilityRiskTier riskFromKey(const QString &key) {
    if (key == QLatin1String("destructive"))
        return CapabilityRiskTier::Destructive;
    if (key == QLatin1String("mutating"))
        return CapabilityRiskTier::Mutating;
    return CapabilityRiskTier::ReadOnly;
}

QByteArray canonicalAuditPayload(const ChangePlanAuditEntry &entry) {
    QJsonObject obj;
    obj.insert(QStringLiteral("entryId"), entry.entryId);
    obj.insert(QStringLiteral("timestampMs"), double(entry.timestampMs));
    obj.insert(QStringLiteral("profileId"), entry.profileId);
    obj.insert(QStringLiteral("database"), entry.database);
    obj.insert(QStringLiteral("schema"), entry.schema);
    obj.insert(QStringLiteral("driver"), databaseKindKey(entry.driver));
    obj.insert(QStringLiteral("actor"), entry.actor);
    obj.insert(QStringLiteral("verdict"), changePlanVerdictKey(entry.verdict));
    obj.insert(QStringLiteral("riskTier"), capabilityRiskTierKey(entry.riskTier));
    obj.insert(QStringLiteral("outcome"), changePlanAuditOutcomeKey(entry.outcome));
    obj.insert(QStringLiteral("repairAttempts"), entry.repairAttempts);
    obj.insert(QStringLiteral("sql"), entry.sql);
    obj.insert(QStringLiteral("rollbackSql"), entry.rollbackSql);
    obj.insert(QStringLiteral("summary"), entry.summary);
    obj.insert(QStringLiteral("prevHash"), entry.prevHash);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QVector<ChangePlanAuditEntry> loadRawEntries(LocalStore &store) {
    const auto raw = store.document(kAuditStoreKey);
    if (!raw.has_value() || raw->isEmpty())
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(*raw);
    if (!doc.isArray())
        return {};
    const QJsonArray arr = doc.array();
    QVector<ChangePlanAuditEntry> out;
    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (arr.at(i).isObject())
            out.append(ChangePlanAuditEntry::fromJson(arr.at(i).toObject()));
    }
    return out;
}

} // namespace

QString changePlanAuditOutcomeKey(ChangePlanAuditOutcome outcome) {
    switch (outcome) {
    case ChangePlanAuditOutcome::ApprovedAndExecuted:
        return QStringLiteral("approved_and_executed");
    case ChangePlanAuditOutcome::ExecutionFailed:
        return QStringLiteral("execution_failed");
    case ChangePlanAuditOutcome::RolledBack:
        return QStringLiteral("rolled_back");
    case ChangePlanAuditOutcome::Rejected:
        return QStringLiteral("rejected");
    case ChangePlanAuditOutcome::Blocked:
        return QStringLiteral("blocked");
    }
    return QStringLiteral("blocked");
}

ChangePlanAuditOutcome changePlanAuditOutcomeFromKey(const QString &key) {
    if (key == QLatin1String("approved_and_executed"))
        return ChangePlanAuditOutcome::ApprovedAndExecuted;
    if (key == QLatin1String("execution_failed"))
        return ChangePlanAuditOutcome::ExecutionFailed;
    if (key == QLatin1String("rolled_back"))
        return ChangePlanAuditOutcome::RolledBack;
    if (key == QLatin1String("rejected"))
        return ChangePlanAuditOutcome::Rejected;
    return ChangePlanAuditOutcome::Blocked;
}

QJsonObject ChangePlanAuditEntry::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("entryId"), entryId);
    obj.insert(QStringLiteral("timestampMs"), double(timestampMs));
    obj.insert(QStringLiteral("profileId"), profileId);
    obj.insert(QStringLiteral("database"), database);
    obj.insert(QStringLiteral("schema"), schema);
    obj.insert(QStringLiteral("driver"), databaseKindKey(driver));
    obj.insert(QStringLiteral("actor"), actor);
    obj.insert(QStringLiteral("verdict"), changePlanVerdictKey(verdict));
    obj.insert(QStringLiteral("riskTier"), capabilityRiskTierKey(riskTier));
    obj.insert(QStringLiteral("outcome"), changePlanAuditOutcomeKey(outcome));
    obj.insert(QStringLiteral("repairAttempts"), repairAttempts);
    obj.insert(QStringLiteral("sql"), sql);
    obj.insert(QStringLiteral("rollbackSql"), rollbackSql);
    obj.insert(QStringLiteral("summary"), summary);
    obj.insert(QStringLiteral("prevHash"), prevHash);
    obj.insert(QStringLiteral("entryHash"), entryHash);
    return obj;
}

ChangePlanAuditEntry ChangePlanAuditEntry::fromJson(const QJsonObject &obj) {
    ChangePlanAuditEntry entry;
    entry.entryId = obj.value(QStringLiteral("entryId")).toString();
    entry.timestampMs = qint64(obj.value(QStringLiteral("timestampMs")).toDouble());
    entry.profileId = obj.value(QStringLiteral("profileId")).toString();
    entry.database = obj.value(QStringLiteral("database")).toString();
    entry.schema = obj.value(QStringLiteral("schema")).toString();
    entry.driver = databaseKindFromKey(obj.value(QStringLiteral("driver")).toString());
    entry.actor = obj.value(QStringLiteral("actor")).toString();
    entry.verdict = verdictFromKey(obj.value(QStringLiteral("verdict")).toString());
    entry.riskTier = riskFromKey(obj.value(QStringLiteral("riskTier")).toString());
    entry.outcome = changePlanAuditOutcomeFromKey(obj.value(QStringLiteral("outcome")).toString());
    entry.repairAttempts = obj.value(QStringLiteral("repairAttempts")).toInt();
    entry.sql = obj.value(QStringLiteral("sql")).toString();
    entry.rollbackSql = obj.value(QStringLiteral("rollbackSql")).toString();
    entry.summary = obj.value(QStringLiteral("summary")).toString();
    entry.prevHash = obj.value(QStringLiteral("prevHash")).toString();
    entry.entryHash = obj.value(QStringLiteral("entryHash")).toString();
    return entry;
}

QString redactChangePlanAuditSql(const QString &sql) {
    QString out = sql;
    static const QRegularExpression identifiedByRe(
        QStringLiteral("(\\bIDENTIFIED\\s+BY\\s+)('(?:''|[^'])*'|\"(?:\"\"|[^\"])*\"|[^\\s;]+)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(identifiedByRe, QStringLiteral("\\1'***REDACTED***'"));
    static const QRegularExpression passwordAssignRe(
        QStringLiteral("(\\bPASSWORD\\s*(?:=|IS)?\\s*)('(?:''|[^'])*'|\"(?:\"\"|[^\"])*\")"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(passwordAssignRe, QStringLiteral("\\1'***REDACTED***'"));
    return out;
}

QString computeChangePlanAuditHash(const ChangePlanAuditEntry &entry) {
    const QByteArray payload = canonicalAuditPayload(entry);
    return QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
}

bool verifyChangePlanAuditChain(const QVector<ChangePlanAuditEntry> &entries,
                                int *brokenIndexOut) {
    for (int i = 0; i < int(entries.size()); ++i) {
        const ChangePlanAuditEntry &e = entries.at(i);
        if (i > 0 && e.prevHash != entries.at(i - 1).entryHash) {
            if (brokenIndexOut)
                *brokenIndexOut = i;
            return false;
        }
        const QString expected = computeChangePlanAuditHash(e);
        if (e.entryHash.isEmpty() || e.entryHash != expected) {
            if (brokenIndexOut)
                *brokenIndexOut = i;
            return false;
        }
    }
    if (brokenIndexOut)
        *brokenIndexOut = -1;
    return true;
}

bool appendChangePlanAuditEntry(LocalStore &store,
                                ChangePlanAuditEntry entry,
                                QString *errorOut) {
    try {
        store.transaction([&]() {
            QVector<ChangePlanAuditEntry> existing = loadRawEntries(store);
            if (entry.entryId.trimmed().isEmpty())
                entry.entryId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (entry.timestampMs <= 0)
                entry.timestampMs = QDateTime::currentMSecsSinceEpoch();
            entry.sql = redactChangePlanAuditSql(entry.sql.left(16384));
            entry.rollbackSql = redactChangePlanAuditSql(entry.rollbackSql.left(8192));
            entry.summary = entry.summary.left(512);
            entry.prevHash = existing.isEmpty() ? QStringLiteral("GENESIS")
                                                : existing.last().entryHash;
            entry.entryHash = computeChangePlanAuditHash(entry);
            existing.append(entry);
            if (int(existing.size()) > kMaxAuditEntries) {
                const int dropCount = int(existing.size()) - kMaxAuditEntries;
                existing.remove(0, dropCount);
                // Re-anchor head prevHash after rolling truncation so retained window remains self-consistent.
                for (int i = 0; i < int(existing.size()); ++i) {
                    if (i == 0)
                        existing[i].prevHash = QStringLiteral("ROTATED");
                    else
                        existing[i].prevHash = existing.at(i - 1).entryHash;
                    existing[i].entryHash = computeChangePlanAuditHash(existing.at(i));
                }
            }
            QJsonArray arr;
            for (int i = 0; i < int(existing.size()); ++i)
                arr.append(existing.at(i).toJson());
            store.putDocument(kAuditStoreKey, QJsonDocument(arr).toJson(QJsonDocument::Compact));
        });
        return true;
    } catch (const std::exception &ex) {
        if (errorOut)
            *errorOut = QString::fromUtf8(ex.what());
        return false;
    } catch (...) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to persist change plan audit entry.");
        return false;
    }
}

QVector<ChangePlanAuditEntry> loadChangePlanAuditEntries(LocalStore &store,
                                                         const QString &profileIdFilter,
                                                         int limit) {
    QVector<ChangePlanAuditEntry> all = loadRawEntries(store);
    const QString filter = profileIdFilter.trimmed();
    QVector<ChangePlanAuditEntry> filtered;
    for (int i = 0; i < int(all.size()); ++i) {
        if (!filter.isEmpty() && all.at(i).profileId != filter)
            continue;
        filtered.append(all.at(i));
    }
    if (limit > 0 && int(filtered.size()) > limit) {
        const int start = int(filtered.size()) - limit;
        QVector<ChangePlanAuditEntry> tail;
        tail.reserve(limit);
        for (int i = start; i < int(filtered.size()); ++i)
            tail.append(filtered.at(i));
        return tail;
    }
    return filtered;
}

} // namespace quesail
