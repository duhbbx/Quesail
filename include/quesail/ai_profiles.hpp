// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "ai_completion.hpp"
#include "ai_local_cli.hpp"
#include "database_types.hpp"
#include <QJsonArray>
#include <QJsonObject>

namespace quesail {

enum class AiProviderKind { Api, Codex, ClaudeCode };

struct AiProfile {
    QString id, name, endpoint, model, executable, reasoning, proxy;
    AiProviderKind provider = AiProviderKind::Api;
    AiApi api = AiApi::ChatCompletions;
    int rounds = 8;
    int maxRetries = 2;
    int contextTokens = 0;
    int outputTokens = 0;
    bool sendApiKey = true;
    int discoveredContextTokens = 0;
    QString providerPreset;
    std::optional<double> temperature;
};

enum class AiDraftTarget { NewQuery, MatchingEditor };
enum class AiChatDensity { Dense, Compact, Medium, Relaxed };

inline constexpr int defaultAiSqlStatements = 12;
inline constexpr int maxAiSqlStatements = 128;
inline constexpr int defaultAiSqlBytes = 12000;
inline constexpr int maxAiSqlBytes = 128 * 1024;

struct AiAssistantPreferences {
    QString fontFamily;
    int fontSize = 0;
    AiChatDensity density = AiChatDensity::Compact;
    bool startInAgent = false;
    bool restoreLastTurn = true;
    bool sendResultPreview = false;
    bool sendCurrentSql = false;
    AiDraftTarget draftTarget = AiDraftTarget::NewQuery;
    bool useCustomSkillDirectory = false;
    QString skillDirectory;
    bool autoSkills = false;
    std::optional<int> maxRetries;
    QString globalPrompt;
    QJsonObject templates;
    int sqlStatementLimit = defaultAiSqlStatements;
    int sqlByteLimit = defaultAiSqlBytes;

    bool operator==(const AiAssistantPreferences &other) const;

};

AiAssistantPreferences loadAiAssistantPreferences(const QString &workspace);
void saveAiAssistantPreferences(const QString &workspace, const AiAssistantPreferences &preferences);

struct AiProfileCatalog {
    QVector<AiProfile> entries;
    QString current;
};

struct AiProfileSecrets {
    QByteArray key;
    QMap<QByteArray, QByteArray> headers;
};

AiProfileCatalog loadAiProfiles(const QString &workspace);
void saveAiProfiles(const QString &workspace, const AiProfileCatalog &catalog);
const AiProfile *activeAiProfile(const AiProfileCatalog &catalog);
AiProfileSecrets loadAiProfileSecrets(const QString &workspace, const AiProfile &profile);
void saveAiProfileSecrets(const QString &workspace, const AiProfile &profile, const AiProfileSecrets &secrets);
int aiContextBudget(const AiProfile &profile);
AiModelRequest aiModelRequest(const AiProfile &profile, const AiProfileSecrets &secrets);
AiCliKind aiCliKind(AiProviderKind provider);

struct AiModelListParseResult {
    bool ok = false;
    QStringList modelIds;
    bool receivedHtmlInsteadOfJson = false;
    QString error;
};
AiModelListParseResult parseAiModelListResponse(const QByteArray &responseBody,
                                                int httpStatusCode = 200);

struct AiHistoryEntry {
    QString id;
    QString timestampUtc;
    QString connectionName;
    QString database;
    QString prompt;
    QString sqlSnippet;
};
QJsonArray serializeAiHistoryEntries(const QVector<AiHistoryEntry> &entries, int maxEntries = 200);
QVector<AiHistoryEntry> parseAiHistoryEntries(const QJsonArray &array, int maxEntries = 200);
QVector<AiHistoryEntry> searchAiHistoryEntries(const QVector<AiHistoryEntry> &entries,
                                               const QString &keyword,
                                               const QString &connectionFilter = {});

struct AiEndpointValidation {
    bool valid = false;
    QString normalizedEndpoint;
    bool isLoopback = false;
    bool usesHttps = false;
    bool allowCustomCaBundle = false;
    QString warning;
    QString error;
};

AiEndpointValidation validateCustomAiEndpoint(const QString &rawEndpoint,
                                              bool legacyCompletionsMode = false,
                                              const QString &customCaPemPath = {});

struct AiProxyConfigValidation {
    bool valid = false;
    QString sanitizedDisplayUrl;
    QString scheme;
    QString host;
    int port = 0;
    bool hasAuth = false;
    QString error;
};

AiProxyConfigValidation validateAiAssistantProxyUrl(const QString &rawProxyUrl);

struct OpenAiCompatibleUrlPlan {
    bool valid = false;
    QString resolvedUrl;
    bool bypassSystemProxy = false;
    QString error;
};

OpenAiCompatibleUrlPlan resolveOpenAiCompatibleRequestUrl(
    const QString &rawBaseUrl,
    const QString &endpointSuffix = QStringLiteral("/models"));

OpenAiCompatibleUrlPlan parseFlexibleLlmHostUrl(const QString &rawHostOrUrl);
bool aiModelRejectsCustomTemperature(const QString &modelName);
QString normalizeOllamaOrCompatibleChatUrl(const QString &rawBaseUrl);
QString buildAzureOpenAiChatCompletionsUrl(const QString &resourceEndpoint,
                                           const QString &deploymentName,
                                           const QString &apiVersion = QStringLiteral("2024-06-01"));
QJsonObject buildOpenAiResponsesApiRequest(const QString &model,
                                           const QString &inputText,
                                           const QString &instructions = {});
QString extractOpenAiResponsesOutputText(const QJsonObject &responseRoot);
QString mergeAiStreamChunkPreservingAnswer(const QString &accumulatedAnswer,
                                           const QString &incomingChunk);
QString buildTextToSqlPromptEnvelope(DatabaseKind kind,
                                     const QStringList &tableSchemas,
                                     const QString &userQuestion);
QString diagnoseAiEndpointHttpError(int httpStatusCode,
                                    const QString &requestUrl,
                                    const QString &responseSnippet);
QString buildGeminiGenerateContentUrl(const QString &baseUrl, const QString &modelName);
QString parseGeminiApiError(const QByteArray &responseBody, int httpStatus);
QString buildDeepSeekChatEndpointUrl(const QString &baseUrl);
struct CustomAiProfileDraft {
    QString name;
    QString provider;
    QString baseUrl;
    QString model;
    bool valid = false;
};
CustomAiProfileDraft normalizeCustomAiProfileForEdit(const QJsonObject &storedObj);

}
