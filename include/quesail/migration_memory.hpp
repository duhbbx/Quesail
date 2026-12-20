// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "migration_engine.hpp"
#include "migration_task.hpp"

#include <QHash>
#include <QMap>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

enum class MigrationAiAutonomyMode {
    Advisory,       // L0: read-only analysis & suggestions
    Copilot,        // L1: propose diff/rules, execute only after user confirmation
    GuardedAutoHeal // L2 (default): bounded automatic retry within allowlist + static guard
};

QString migrationAiAutonomyModeKey(MigrationAiAutonomyMode mode);
QString migrationAiAutonomyModeLabel(MigrationAiAutonomyMode mode);
MigrationAiAutonomyMode migrationAiAutonomyModeFromKey(const QString &key);

struct MigrationMemoryDecision {
    QString id;
    QString scope;     // e.g. "global", "index:columnstore", "schema:sales"
    QString decision;  // e.g. "skip_with_warning", "widen_varchar_1.5x"
    QString rationale;
    QString createdAt;
    bool pinned = false;
};

struct MigrationMemoryL1Facts {
    DatabaseKind sourceDriver = DatabaseKind::Unknown;
    DatabaseKind targetDriver = DatabaseKind::Unknown;
    QString sourceVersion;
    QString targetVersion;
    QString sourceCharset;
    QString targetCharset;
    QMap<QString, QString> schemaMappings;
    IdentifierCasePolicy identifierCasePolicy = IdentifierCasePolicy::Preserve;
    bool caseSensitiveMatching = false;
    QString lengthPolicySummary;
    QVector<MigrationMemoryDecision> confirmedDecisions;
};

struct MigrationVerifiedRule {
    QString ruleId;
    QString phase;          // "S4", "S5", "S6"
    QString errorCode;
    QString errorSignature; // normalized signature from normalizeMigrationErrorSignature()
    MigrationErrorCategory errorCategory = MigrationErrorCategory::Syntax;
    QString sourcePattern;
    QString targetPattern;
    QString rationale;
    bool regexMode = false;
    QStringList verifiedObjectKeys;
    int hitCount = 0;
    QString updatedAt;
    bool enabled = true;
};

struct MigrationAttemptEntry {
    int attempt = 1;
    QString timestamp;
    QString stepId;
    MigrationPhase phase = MigrationPhase::SchemaCreate;
    MigrationErrorCategory errorCategory = MigrationErrorCategory::Other;
    QString errorCode;
    QString errorMessage;
    QString triedSqlHash;
    QString triedSqlPreview;
    QString outcome; // "failed", "rejected_by_guard", "succeeded"
    QString rejectedHypothesis;
};

struct MigrationCopilotMessage {
    QString role; // "user", "assistant", "system"
    QString timestamp;
    QString stage;
    QString objectKey;
    QString text;
};

struct MigrationTaskMemory {
    int schemaVersion = 1;
    QString taskId;
    QString updatedAt;
    MigrationAiAutonomyMode autonomyMode = MigrationAiAutonomyMode::GuardedAutoHeal;
    int maxAutoRetryRounds = 2;
    bool allowSampleInspect = false;
    bool archivedReadOnly = false;
    MigrationMemoryL1Facts l1Facts;
    QVector<MigrationVerifiedRule> l2VerifiedRules;
    QHash<QString, QVector<MigrationAttemptEntry>> l3Attempts;
    QVector<MigrationCopilotMessage> chatHistory;
};

struct MigrationContextAssembly {
    QString formattedPrompt;
    QStringList referencedMemoryIds;
    int estimatedTokens = 0;
};

/** Returns `<taskDir>/<taskId>.memory.json`. */
QString migrationMemoryFilePath(const QString &taskDir, const QString &taskId);

/** Atomically persists credential-free task shared memory (L1-L3) using QSaveFile. */
bool saveMigrationMemory(const QString &taskDir, const MigrationTaskMemory &memory, QString *errorOut = nullptr);

/** Loads persisted task memory; returns false (and initializes defaults for taskId) if missing or invalid. */
bool loadMigrationMemory(const QString &taskDir, const QString &taskId, MigrationTaskMemory &out);

/** Deletes `<taskDir>/<taskId>.memory.json` if present. */
bool deleteMigrationMemory(const QString &taskDir, const QString &taskId);

/** Computes a whitespace-normalized SHA-256 hex digest for deduplicating tried SQL candidates. */
QString computeMigrationSqlHash(const QString &sql);

/** Synchronizes L1 facts (dialects, versions, charsets, schema mappings, length/case policy) from task metadata/plan. */
void syncMigrationMemoryL1(MigrationTaskMemory &memory, const MigrationTaskRecord &task,
                           const MigrationTaskPlan *plan = nullptr);

/** Inserts or updates an L1 decision; ignored when memory.archivedReadOnly is true. */
void upsertMemoryDecision(MigrationTaskMemory &memory, const MigrationMemoryDecision &decision);
bool removeMemoryDecision(MigrationTaskMemory &memory, const QString &decisionId);

/** Promotes or updates an L2 verified rewrite rule; ignored when memory.archivedReadOnly is true. */
void recordVerifiedRewriteRule(MigrationTaskMemory &memory, const MigrationVerifiedRule &rule,
                               const QString &verifiedObjectKey = {});
bool setVerifiedRuleEnabled(MigrationTaskMemory &memory, const QString &ruleId, bool enabled);
bool removeVerifiedRule(MigrationTaskMemory &memory, const QString &ruleId);

/** Appends an L3 attempt entry (bounded to the latest 20 entries per objectKey). */
void recordMigrationAttempt(MigrationTaskMemory &memory, const QString &objectKey, MigrationAttemptEntry entry);

/** Returns true if candidateSql (by normalized SHA-256 hash) was already tried and failed/rejected for objectKey. */
bool hasTriedMigrationSql(const MigrationTaskMemory &memory, const QString &objectKey, const QString &candidateSql);

/** Appends a copilot message (bounded to latest 60 messages). */
void appendCopilotMessage(MigrationTaskMemory &memory, const MigrationCopilotMessage &msg);

/** Finds the highest-confidence enabled L2 verified rule matching the failure & candidate text. */
std::optional<MigrationVerifiedRule> findMatchingVerifiedRule(const MigrationTaskMemory &memory,
                                                              const QString &errorSignature,
                                                              MigrationErrorCategory category,
                                                              const QString &phase,
                                                              const QString &candidateText);

/** Applies an L2 rewrite rule to ddl; sets *changedOut if the output differs. */
QString applyVerifiedRewriteRule(const MigrationVerifiedRule &rule, const QString &ddl, bool *changedOut = nullptr);

/** Builds a token-budgeted prompt context from L1-L3 memory plus SchemaRagIndex retrieval and optional L4 KB around objectKey. */
struct MigrationDialectKbRule;
struct MigrationDialectKnowledgeBase;

/** Workspace-level desensitized dialect rewrite rule (L4). */
struct MigrationDialectKbRule {
    QString kbRuleId;
    DatabaseKind sourceDriver = DatabaseKind::Unknown;
    DatabaseKind targetDriver = DatabaseKind::Unknown;
    QString phase; // "S4", "S5", "S6"
    QString errorCode;
    QString errorSignature;
    MigrationErrorCategory errorCategory = MigrationErrorCategory::Syntax;
    QString sourcePattern;
    QString targetPattern;
    QString rationale;
    bool regexMode = false;
    int verifiedCount = 1;
    bool enabled = true;
    QString updatedAt;
};

struct MigrationDialectKnowledgeBase {
    int schemaVersion = 1;
    QString updatedAt;
    QVector<MigrationDialectKbRule> rules;
};

/** Returns `<dataDir>/migration_kb.json`. */
QString migrationKnowledgeBaseFilePath(const QString &dataDir);

/** Atomically saves workspace L4 knowledge base (applying defensive desensitization). */
bool saveMigrationKnowledgeBase(const QString &dataDir,
                                  const MigrationDialectKnowledgeBase &kb,
                                  QString *errorOut = nullptr);

/** Loads workspace L4 knowledge base; returns false if missing or invalid. */
bool loadMigrationKnowledgeBase(const QString &dataDir, MigrationDialectKnowledgeBase &out);

/** Exports L4 knowledge base to an arbitrary JSON file path. */
bool exportMigrationKnowledgeBaseToFile(const QString &filePath,
                                          const MigrationDialectKnowledgeBase &kb,
                                          QString *errorOut = nullptr);

/** Imports L4 knowledge base rules from JSON file (desensitizes and merges/deduplicates). */
bool importMigrationKnowledgeBaseFromFile(const QString &filePath,
                                            MigrationDialectKnowledgeBase &kb,
                                            int *importedCountOut = nullptr,
                                            QString *errorOut = nullptr);

/** Strips business schema/table/object names, PII, credentials, and sensitive literals into L4 placeholders. */
QString desensitizeTextForL4Rule(const QString &text,
                                 const QStringList &knownSchemas = {},
                                 const QStringList &knownObjects = {});

/** Abstracts a verified L2 task rule into a shareable, desensitized L4 dialect KB rule. */
MigrationDialectKbRule abstractL2RuleToL4KbRule(const MigrationVerifiedRule &l2Rule,
                                                DatabaseKind sourceDriver,
                                                DatabaseKind targetDriver,
                                                const QStringList &knownSchemas = {},
                                                const QStringList &knownObjects = {});

void upsertKnowledgeBaseRule(MigrationDialectKnowledgeBase &kb, const MigrationDialectKbRule &rule);
bool setKnowledgeBaseRuleEnabled(MigrationDialectKnowledgeBase &kb, const QString &kbRuleId, bool enabled);
bool removeKnowledgeBaseRule(MigrationDialectKnowledgeBase &kb, const QString &kbRuleId);

QVector<MigrationDialectKbRule> queryKnowledgeBaseRulesForDialects(const MigrationDialectKnowledgeBase &kb,
                                                                   DatabaseKind sourceDriver,
                                                                   DatabaseKind targetDriver,
                                                                   bool enabledOnly = true);

/** Mounts matching enabled L4 rules into task L2 memory (deduplicated) for a task with zero prior retries. */
int mountKnowledgeBaseRulesIntoTaskMemory(MigrationTaskMemory &memory,
                                          const MigrationDialectKnowledgeBase &kb,
                                          DatabaseKind sourceDriver,
                                          DatabaseKind targetDriver);

MigrationContextAssembly buildMigrationPromptContext(const MigrationTaskMemory &memory,
                                                     const QString &stage,
                                                     const QString &objectKey,
                                                     const MigrationTaskPlan *plan = nullptr,
                                                     int tokenBudget = 4096,
                                                     const MigrationDialectKnowledgeBase *kb = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MigrationAiAutonomyMode)
Q_DECLARE_METATYPE(quesail::MigrationTaskMemory)
Q_DECLARE_METATYPE(quesail::MigrationDialectKbRule)
Q_DECLARE_METATYPE(quesail::MigrationDialectKnowledgeBase)
