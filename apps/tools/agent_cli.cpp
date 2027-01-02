#include "agent_cli.hpp"
#include "agent_mcp.hpp"
#include "cli_ci_commands.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/ai_local_cli.hpp"
#include "quesail/ai_agent.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/automation_pipeline.hpp"
#include "quesail/web_workbench.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/credentials.hpp"
#include "quesail/local_store.hpp"
#include "quesail/version.hpp"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <stdexcept>

using namespace quesail;

namespace {
bool writeCsv(const QJsonObject &result) {
    if (!result.value("columns").isArray() || !result.value("rows").isArray())
        return false;
    const auto writeRow = [](const QJsonArray &row) {
        QByteArray line;
        bool first = true;
        for (const auto &value : row) {
            if (!first)
                line += ',';
            first = false;
            QString field = value.isString() ? value.toString() : value.isNull() ? QString() : value.toVariant().toString();
            if (value.isObject() || value.isArray()) {
                const auto json = value.isObject() ? QJsonDocument(value.toObject()) : QJsonDocument(value.toArray());
                field = QString::fromUtf8(json.toJson(QJsonDocument::Compact));
            }
            line += '"' + field.toUtf8().replace("\"", "\"\"") + '"';
        }
        line += '\n';
        return std::fwrite(line.constData(), 1, size_t(line.size()), stdout) == size_t(line.size());
    };
    bool good = writeRow(result.value("columns").toArray());
    for (const auto &row : result.value("rows").toArray())
        good = writeRow(row.toArray()) && good;
    std::fflush(stdout);
    return good;
}
QString readInput(const QString &file = {}) {
    QFile input(file);
    if (!(file.isEmpty() ? input.open(stdin, QIODevice::ReadOnly) : input.open(QIODevice::ReadOnly)))
        throw std::runtime_error("Could not open standard input.");
    const auto bytes = input.read(64 * 1024 + 1);
    if (bytes.size() > 64 * 1024)
        throw std::runtime_error("Standard input exceeds 64 KiB.");
    const auto text = QString::fromUtf8(bytes);
    if (text.toUtf8() != bytes || text.contains(QChar::Null))
        throw std::runtime_error("Standard input must be valid UTF-8 text.");
    return text;
}

AgentToolResult askModel(const QCommandLineParser &parser, const QString &directory, const AgentScope &scope) {
    const auto question = readInput(parser.value("file")).trimmed();
    const auto dialect = parser.value("dialect");
    if (question.isEmpty() || question.size() > 10000 || dialect.size() > 200)
        return {{}, "INVALID_QUESTION", "Provide a question of 1 to 10,000 characters on stdin."};
    QJsonObject input{{"question", question}};
    if (!dialect.isEmpty())
        input.insert("dialect", dialect);

    const auto workspace = localStorePath(directory);
    const auto catalog = loadAiProfiles(workspace);
    const auto *selected = activeAiProfile(catalog);
    if (parser.isSet("profile")) {
        const auto name = parser.value("profile");
        const auto found = std::find_if(catalog.entries.cbegin(), catalog.entries.cend(), [&name](const auto &entry) {
            return entry.id == name || entry.name == name;
        });
        if (found == catalog.entries.cend())
            return {{}, "MODEL_PROFILE_NOT_FOUND", "Choose a model profile configured in Quesail."};
        selected = &*found;
    }
    QString provider = parser.value("provider");
    if (selected && !parser.isSet("provider") && !parser.isSet("endpoint")) {
        provider = selected->provider == AiProviderKind::Codex ? "codex" :
                   selected->provider == AiProviderKind::ClaudeCode ? "claude" : "api";
    }
    const auto messages = aiAssistantMessages(input, !scope.connection.isEmpty());
    QEventLoop waiting;
    bool done = false;
    AgentToolResult result;
    const auto success = [&](const QString &answer) {
        result.data = {{"answer", answer}, {"sqlDraft", aiSqlDraft(answer)}};
        done = true;
        waiting.quit();
    };
    const auto failure = [&](const QString &message) {
        result = {{}, "MODEL_REQUEST_FAILED", message};
        done = true;
        waiting.quit();
    };
    AiCompletion client;
    AiLocalCli local;
    AiAgent agent;
    if (provider == "codex" || provider == "claude") {
        QObject::connect(&local, &AiLocalCli::completed, &waiting, success);
        QObject::connect(&local, &AiLocalCli::failed, &waiting, failure);
        QString prompt;
        for (const auto &entry : messages)
            prompt += entry.toObject().value("content").toString() + "\n\n";
        local.run(provider == "codex" ? AiCliKind::Codex : AiCliKind::ClaudeCode,
                  parser.isSet("executable") || !selected ? parser.value("executable") : selected->executable,
                  parser.isSet("model") || !selected ? parser.value("model") : selected->model,
                  prompt, directory, scope);
    } else if (provider == "api") {
        AiProfile use = selected ? *selected : AiProfile{};
        if (parser.isSet("api")) {
            const auto style = parser.value("api");
            if (!QStringList{"chat", "responses", "anthropic"}.contains(style))
                return {{}, "INVALID_API", "Choose chat, responses, or anthropic for --api."};
            use.api = aiApiFromKey(style);
        }
        if (parser.isSet("endpoint"))
            use.endpoint = aiCompletionEndpoint(parser.value("endpoint"), use.api).toString();
        if (parser.isSet("model"))
            use.model = parser.value("model");
        if (use.endpoint.isEmpty() || use.model.trimmed().isEmpty())
            return {{}, "MODEL_NOT_CONFIGURED", "Configure a model in Quesail or pass --endpoint and --model."};
        auto credentials = selected && use.api == selected->api && use.endpoint == selected->endpoint ?
            loadAiProfileSecrets(workspace, *selected) : AiProfileSecrets{};
        if (credentials.key.isEmpty())
            credentials.key = qgetenv("QUESAIL_AI_API_KEY");
        const auto options = aiModelRequest(use, credentials);
        if (scope.connection.isEmpty()) {
            QObject::connect(&client, &AiCompletion::completed, &waiting, success);
            QObject::connect(&client, &AiCompletion::failed, &waiting, failure);
            client.send(options, messages);
        } else {
            QObject::connect(&agent, &AiAgent::completed, &waiting, success);
            QObject::connect(&agent, &AiAgent::failed, &waiting, failure);
            agent.start(localStorePath(directory), scope, options, messages);
        }
    } else {
        return {{}, "INVALID_PROVIDER", "Choose api, codex, or claude for --provider."};
    }
    if (!done)
        waiting.exec();
    return result;
}

int fail(const QString &code, const QString &message) {
    writeAgentJson(stderr, AgentToolResult{{}, code, message}.json());
    return 1;
}
}

int runAgentCliMain(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("Quesail");
    app.setOrganizationName("Quesail");
    app.setApplicationVersion(quesail::versionString());

    QCommandLineParser parser;
    parser.setApplicationDescription("Quesail database tools for AI agents. Successful commands print JSON.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"endpoint", "OpenAI-compatible endpoint for ask.", "url"});
    parser.addOption({"model", "Model name for ask.", "name"});
    parser.addOption({"api", "API style for ask (chat, responses, anthropic).", "style", "chat"});
    parser.addOption({"profile", "Saved Quesail model profile ID or name for ask.", "profile"});
    parser.addOption({"provider", "Provider for ask (api, codex, claude).", "provider", "api"});
    parser.addOption({"executable", "Override the local Codex or Claude Code executable.", "path"});
    parser.addOption({"file", "Read SQL, structured select JSON, or a prompt from this file.", "path"});
    parser.addOption({"var", "Variable override (key=value) for pipeline execution (repeatable).", "kv"});
    parser.addOption({"validate", "Validate a pipeline definition without executing it."});
    parser.addOption({"dry-run", "Simulate a pipeline run without database writes or webhooks."});
    parser.addOption({"report-out", "Write pipeline execution report (markdown/json) to this file.", "path"});
    parser.addOption({"export-gha", "Print a GitHub Actions YAML workflow for the pipeline."});
    parser.addOption({"dialect", "SQL dialect to include with ask.", "name"});
    parser.addOption({"port", "Loopback HTTP MCP port (0 chooses a free port).", "port", "5225"});
    parser.addOption({"transport", "MCP configuration transport (stdio or http).", "transport", "stdio"});
    parser.addOption({"rotate", "Rotate the stored HTTP MCP token."});
    parser.addOption({"format", "Output format (json, csv for row results, or codex for configuration).", "format", "json"});
    parser.addOption({"data-dir", "Use this Quesail workspace directory.", "path"});
    parser.addOption({"connection", "ID from the connections command.", "id"});
    parser.addOption({"project", "Filter connections by project ID or name.", "project"});
    parser.addOption({"global-only", "List only global connections."});
    parser.addOption({"database", "Bind tools to the selected database name.", "name"});
    parser.addOption({"read-only", "Restrict this MCP invocation to read-only tools."});
    parser.addOption({"allow-review-request", "Allow one scoped SQL proposal for manual desktop review in read-only stdio MCP."});
    parser.addOption({"schema", "Restrict discovery to one schema.", "name"});
    parser.addOption({"filter", "Search object names for this substring.", "text"});
    parser.addOption({"columns", "One exact column name per --columns option for sample.", "name"});
    parser.addOption({"object", "Exact object name for describe.", "name"});
    parser.addOption({"limit", "Maximum number of objects or query rows.", "count"});
    parser.addOption({"skills-dir", "Parent directory for the Quesail Skill.", "path"});
    parser.addOption({"kind", "Object or DDL kind for catalog, ddl, dependencies, or objects.", "kind"});
    parser.addOption({"text", "Search text for search.", "text"});
    parser.addOption({"scope", "Search scope (objects, definitions, comments, data, all).", "scope"});
    parser.addOption({"transactional", "Wrap execute SQL statements in a transaction."});
    parser.addOption({"node-kind", "Catalog node kind for catalog.", "kind"});
    parser.addOption({"node-name", "Catalog node name for catalog.", "name"});
    parser.addOption({"bind", "Bind address for web workbench server.", "addr", "127.0.0.1"});
    parser.addOption({"token", "Bearer authentication token for web workbench.", "token"});
    parser.addPositionalArgument("command", "connections, projects, server-info, catalog, schemas, objects, describe, ddl, dependencies, search, explain, sample, select, query, execute, command-read, command-execute, ask, doctor, capabilities, context, open, open-sql, pipeline, web, lint, profile, schema-diff, migration-preflight, impact, pii-scan, storage-audit, subset-extract, semantic-graph, mcp, serve, config, agent setup, agent status, or agent http-token.");
    QStringList args = app.arguments();
    if (args.size() > 1 && args.at(1) == QLatin1String("--quesail-cli"))
        args.removeAt(1);
    if (args.size() > 1 && quesail::cli::isCiCommand(args.at(1)))
        return quesail::cli::runCiCommand(args.at(1), args);
    parser.process(args);

    const auto words = parser.positionalArguments();
    if (words.isEmpty())
        parser.showHelp(1);
    const auto directory = parser.isSet("data-dir") ?
        QDir(parser.value("data-dir")).absolutePath() : defaultWorkspaceDirectory();
    const auto workspace = localStorePath(directory);
    const auto command = words.front();
    const auto launcher = agentExecutable();
    const auto executable = launcher.isEmpty() ? app.applicationFilePath() : launcher;
    try {
        bool validPort = false;
        const auto port = parser.value("port").toInt(&validPort);
        if (!validPort || port < 0 || port > 65535)
            return fail("INVALID_PORT", "Use a port between 0 and 65535.");
        if (words == QStringList{"agent", "http-token"}) {
            if (!QFileInfo(workspace).isFile())
                return fail("WORKSPACE_UNAVAILABLE", "Open Quesail to initialize this workspace.");
            auto token = agentHttpToken(workspace);
            if (token.isEmpty() || parser.isSet("rotate"))
                token = rotateAgentHttpToken(workspace);
            writeAgentJson(stdout, {{"token", QString::fromLatin1(token)}});
            return 0;
        }
        if (command == "agent" && words.size() == 2 && (words.at(1) == "setup" || words.at(1) == "status")) {
            const auto skills = parser.isSet("skills-dir") ? QDir(parser.value("skills-dir")).absolutePath() :
                QDir(QDir::homePath()).filePath(".agents/skills");
            if (words.at(1) == "status") {
                writeAgentJson(stdout, agentSkillStatus(skills));
                return 0;
            }
            const auto path = installAgentSkill(skills);
            writeAgentJson(stdout, {{"skill", path}, {"mcp", agentClientConfig(executable, directory)}});
            return 0;
        }
        if (words.size() != 1 || !QStringList{"mcp", "config", "connections", "projects", "server-info", "catalog", "schemas", "objects", "describe", "ddl", "dependencies", "search", "explain", "sample", "select", "query", "execute", "command-read", "command-execute", "ask", "doctor", "capabilities", "context", "serve", "open", "open-sql", "pipeline", "web"}.contains(command))
            return fail("INVALID_COMMAND", "Run quesail-cli --help for supported commands.");
        if (command == "projects") {
            const auto ws = ProfileStore(workspace).loadWorkspace();
            QJsonArray items;
            for (int i = 0; i < int(ws.projects.size()); ++i) {
                const auto &proj = ws.projects.at(i);
                QJsonObject obj = connectionProjectJson(proj);
                obj.insert(QStringLiteral("connectionCount"), countConnectionsInProject(ws.connections, proj.id));
                obj.insert(QStringLiteral("visibleConnectionCount"),
                           int(visibleConnectionsForProject(ws.connections, ws.projects, proj.id, true).size()));
                items.append(obj);
            }
            writeAgentJson(stdout, QJsonObject{
                {QStringLiteral("activeProjectId"), ws.activeProjectId},
                {QStringLiteral("globalConnectionCount"), countGlobalConnections(ws.connections)},
                {QStringLiteral("projects"), items}
            });
            return 0;
        }
        if (command == "pipeline") {
            const auto pipelinePath = parser.value("file");
            if (pipelinePath.trimmed().isEmpty())
                return fail("INVALID_FILE", "Pass a pipeline JSON file via --file.");
            AutomationPipeline pipeline;
            QString err;
            if (!loadAutomationPipelineFile(pipelinePath, pipeline, &err))
                return fail("PIPELINE_LOAD_FAILED", err);
            QMap<QString, QString> varOverrides;
            const QStringList rawVars = parser.values("var");
            for (int vi = 0; vi < rawVars.size(); ++vi) {
                const QString &entry = rawVars.at(vi);
                const int eq = entry.indexOf(QLatin1Char('='));
                if (eq > 0)
                    varOverrides.insert(entry.left(eq).trimmed(), entry.mid(eq + 1));
            }
            if (parser.isSet("export-gha")) {
                const QByteArray yaml = buildAutomationGithubActionsYaml(pipelinePath, pipeline).toUtf8();
                std::fwrite(yaml.constData(), 1, size_t(yaml.size()), stdout);
                std::fflush(stdout);
                return 0;
            }
            QVector<ConnectionProfile> storedProfiles;
            try {
                storedProfiles = ProfileStore(workspace).loadWorkspace().connections;
            } catch (...) {
            }
            const auto resolver = [&](const QString &connId, ConnectionProfile &out) -> bool {
                for (const auto &p : storedProfiles) {
                    if (p.id == connId || p.name == connId) {
                        out = p;
                        useSessionCredentialsOnly(out);
                        return true;
                    }
                }
                return false;
            };
            if (parser.isSet("validate")) {
                const auto val = validateAutomationPipeline(pipeline, resolver);
                QJsonArray issuesJson;
                for (int ii = 0; ii < val.issues.size(); ++ii) {
                    const auto &iss = val.issues.at(ii);
                    issuesJson.append(QJsonObject{
                        {"severity", iss.isError ? QStringLiteral("error") : QStringLiteral("warning")},
                        {"stepId", iss.stepId},
                        {"message", iss.message}
                    });
                }
                writeAgentJson(val.valid ? stdout : stderr, QJsonObject{
                    {"valid", val.valid},
                    {"issues", issuesJson}
                });
                return val.valid ? 0 : 1;
            }
            const bool dryRun = parser.isSet("dry-run");
            const auto report = runAutomationPipelineWithOptions(pipeline, resolver, varOverrides, dryRun);
            QByteArray renderedBytes;
            if (parser.value("format") == "markdown") {
                renderedBytes = formatAutomationReportMarkdown(report).toUtf8();
                std::fwrite(renderedBytes.constData(), 1, size_t(renderedBytes.size()), stdout);
                std::fflush(stdout);
            } else {
                QJsonArray stepsJson;
                for (const auto &sr : report.stepReports) {
                    stepsJson.append(QJsonObject{
                        {"stepId", sr.stepId}, {"stepName", sr.stepName},
                        {"success", sr.success}, {"skipped", sr.skipped},
                        {"attempts", sr.attempts}, {"elapsedMs", sr.elapsedMs},
                        {"summary", sr.summary}, {"error", sr.error}
                    });
                }
                const QJsonObject outObj{
                    {"pipelineName", report.pipelineName},
                    {"dryRun", dryRun},
                    {"success", report.success},
                    {"cancelled", report.cancelled},
                    {"totalElapsedMs", report.totalElapsedMs},
                    {"error", report.error},
                    {"steps", stepsJson}
                };
                renderedBytes = QJsonDocument(outObj).toJson(QJsonDocument::Indented);
                writeAgentJson(report.success ? stdout : stderr, outObj);
            }
            const QString reportOut = parser.value("report-out").trimmed();
            if (!reportOut.isEmpty()) {
                QSaveFile rf(reportOut);
                if (rf.open(QIODevice::WriteOnly)) {
                    rf.write(renderedBytes);
                    rf.commit();
                }
            }
            return report.success ? 0 : 1;
        }
        if (command == "web") {
            QString token = parser.value("token");
            if (token.isEmpty())
                token = QString::fromUtf8(qgetenv("QUESAIL_WEB_TOKEN"));
            if (token.isEmpty())
                return fail("MISSING_TOKEN", "Specify --token or set QUESAIL_WEB_TOKEN for web workbench.");
            WebWorkbenchConfig cfg;
            cfg.bindAddress = parser.value("bind").trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : parser.value("bind").trimmed();
            cfg.port = quint16(parser.isSet("port") ? port : 8420);
            cfg.authToken = token;
            cfg.dataDirectory = directory;
            cfg.readOnlyMode = true;
            WebWorkbenchServer server(cfg);
            QString err;
            if (!server.start(&err))
                return fail("WEB_START_FAILED", err);
            writeAgentJson(stdout, QJsonObject{
                {"status", "listening"},
                {"bind", cfg.bindAddress},
                {"port", int(server.serverPort())},
                {"readOnly", cfg.readOnlyMode}
            });
            return app.exec();
        }
        const AgentScope scope{parser.value("connection"), parser.value("database"), parser.value("schema")};
        const bool readOnly = parser.isSet("read-only");
        const bool allowReviewRequest = parser.isSet("allow-review-request");
        if (allowReviewRequest && (command != "mcp" || !readOnly || scope.connection.isEmpty()))
            return fail("INVALID_SCOPE", "SQL review requests require scoped, read-only stdio MCP.");
        if (command == "mcp" || command == "serve") {
            if (scope.connection.isEmpty() && (!scope.database.isEmpty() || !scope.schema.isEmpty()))
                return fail("INVALID_SCOPE", "A database or schema binding requires --connection.");
            return command == "serve" ? runAgentHttpMcp(workspace, scope, port, readOnly) :
                                      runAgentStdioMcp(workspace, scope, readOnly, allowReviewRequest);
        }
        if (command == "doctor" || command == "capabilities") {
            const auto connections = runAgentTool(workspace, "quesail_connections", {});
            if (!connections)
                return fail(connections.code, connections.message);
            QJsonObject info{{"version", quesail::versionString()}, {"workspaceExists", QFileInfo(workspace).isFile()},
                             {"authorizedConnections", connections.data.value("connections").toArray().size()},
                             {"codexAvailable", !aiCliExecutable(AiCliKind::Codex).isEmpty()},
                             {"claudeCodeAvailable", !aiCliExecutable(AiCliKind::ClaudeCode).isEmpty()}};
            if (command == "capabilities") {
                info.insert("connections", connections.data.value("connections"));
                info.insert("tools", agentToolDefinitions());
            }
            writeAgentJson(stdout, info);
            return 0;
        }
        if (command == "config") {
            const auto format = parser.value("format");
            const auto transport = parser.value("transport");
            if (transport != "stdio" && transport != "http")
                return fail("INVALID_TRANSPORT", "Choose stdio or http.");
            const auto token = transport == "http" ? agentHttpToken(workspace) : QByteArray{};
            if (transport == "http" && (!validAgentHttpToken(token) || port == 0))
                return fail("HTTP_CONFIG_UNAVAILABLE", "Set up the HTTP token and specify the service port.");
            if (format == "json")
                writeAgentJson(stdout, transport == "http" ? agentHttpConfig(port, token) : agentClientConfig(executable, directory));
            else if (format == "codex") {
                const auto config = (transport == "http" ? agentHttpCodexConfig(port, token) :
                                                          agentCodexConfig(executable, directory)).toUtf8();
                std::fwrite(config.constData(), 1, size_t(config.size()), stdout);
            } else
                return fail("INVALID_FORMAT", "Choose json or codex.");
            return 0;
        }
        if (command == "ask") {
            const auto result = askModel(parser, directory, scope);
            writeAgentJson(result ? stdout : stderr, result.json());
            return result ? 0 : 1;
        }
        QJsonObject arguments;
        for (const auto &option : {QString("connection"), QString("database"), QString("schema"), QString("object"), QString("filter"), QString("kind"), QString("text"), QString("scope")})
            if (parser.isSet(option))
                arguments.insert(option, parser.value(option));
        if (parser.isSet("node-kind")) arguments.insert("nodeKind", parser.value("node-kind"));
        if (parser.isSet("node-name")) arguments.insert("nodeName", parser.value("node-name"));
        if (parser.isSet("transactional")) arguments.insert("transactional", true);
        if (parser.isSet("columns"))
            arguments.insert("columns", QJsonArray::fromStringList(parser.values("columns")));
        if (parser.isSet("limit")) {
            bool valid = false;
            const int limit = parser.value("limit").toInt(&valid);
            if (!valid)
                return fail("INVALID_LIMIT", "--limit must be an integer.");
            arguments.insert("limit", limit);
        }
        if (command == "query" || command == "explain" || command == "execute")
            arguments.insert("sql", readInput(parser.value("file")));
        if (command == "command-read" || command == "command-execute")
            arguments.insert("command", readInput(parser.value("file")));
        if (command == "select") {
            const auto request = QJsonDocument::fromJson(readInput(parser.value("file")).toUtf8());
            if (!request.isObject())
                return fail("INVALID_SELECT", "Pass a structured select JSON object on stdin or with --file.");
            auto spec = request.object();
            for (auto it = arguments.begin(); it != arguments.end(); ++it)
                spec.insert(it.key(), it.value());
            arguments = std::move(spec);
        }
        if (command == "open" || command == "open-sql") {
            if (command == "open-sql")
                arguments.insert("sql", readInput(parser.value("file")));
            const auto result = requestAgentDesktop(workspace,
                command == "open" ? QString("quesail_open_object") : QString("quesail_open_sql_draft"), arguments);
            writeAgentJson(result ? stdout : stderr, result.json());
            return result ? 0 : 1;
        }
        if (command == "connections" && parser.isSet("project") && parser.isSet("global-only"))
            return fail("INVALID_ARGUMENTS", "Cannot combine --project and --global-only.");
        auto toolName = command;
        toolName.replace('-', '_');
        auto result = runAgentTool(workspace, "quesail_" + toolName, arguments);
        if (result && command == "connections") {
            const auto ws = ProfileStore(workspace).loadWorkspace();
            QString filterProjectId;
            const bool globalOnly = parser.isSet("global-only");
            if (parser.isSet("project")) {
                const auto *matched = findConnectionProjectByIdOrName(ws.projects, parser.value("project"));
                if (!matched)
                    return fail("PROJECT_NOT_FOUND", "No project matched --project.");
                filterProjectId = matched->id;
            }
            QHash<QString, ConnectionProfile> byId;
            for (int i = 0; i < int(ws.connections.size()); ++i)
                byId.insert(ws.connections.at(i).id, ws.connections.at(i));
            QJsonArray filtered;
            const QJsonArray rawList = result.data.value(QStringLiteral("connections")).toArray();
            for (int i = 0; i < int(rawList.size()); ++i) {
                QJsonObject item = rawList.at(i).toObject();
                const QString id = item.value(QStringLiteral("id")).toString();
                const auto it = byId.constFind(id);
                if (it != byId.constEnd()) {
                    const auto &profile = it.value();
                    if (globalOnly && profile.scope != ConnectionScope::Global)
                        continue;
                    if (!filterProjectId.isEmpty() &&
                        !isConnectionVisibleInProject(profile, ws.projects, filterProjectId, true))
                        continue;
                    item.insert(QStringLiteral("scope"), connectionScopeKey(profile.scope));
                    item.insert(QStringLiteral("projectId"), profile.projectId);
                    item.insert(QStringLiteral("projectName"), connectionProjectDisplayName(profile, ws.projects));
                } else if (globalOnly || !filterProjectId.isEmpty()) {
                    continue;
                }
                filtered.append(item);
            }
            result.data.insert(QStringLiteral("connections"), filtered);
            if (!filterProjectId.isEmpty())
                result.data.insert(QStringLiteral("projectId"), filterProjectId);
        }
        if (result && parser.value("format") == "csv") {
            if (!writeCsv(result.data))
                return fail("CSV_UNAVAILABLE", "CSV output requires a row-producing tool.");
        } else {
            writeAgentJson(result ? stdout : stderr, result.json());
        }
        return result ? 0 : 1;
    } catch (const std::exception &error) {
        return fail("LOCAL_ERROR", QString::fromUtf8(error.what()).left(600));
    }
}

#ifndef QUESAIL_EMBEDDED_AGENT_CLI
int main(int argc, char **argv) {
    return runAgentCliMain(argc, argv);
}
#endif
