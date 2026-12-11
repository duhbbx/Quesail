#include "agent_ssh.hpp"
#include "quesail/credentials.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/server_tools.hpp"
#include "quesail/ssh_session.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>

namespace quesail {
namespace {
AgentToolResult fail(const QString &code, const QString &message) { return {{}, code, message}; }

QJsonObject strProp(const QString &description, int maxLength) {
    return {{"type", "string"}, {"description", description}, {"maxLength", maxLength}};
}

QJsonObject defineSsh(const QString &name, const QString &description, QJsonObject properties,
                      QJsonArray required, bool readOnly) {
    properties.insert("connection", strProp("Authorized SSH connection ID", 256));
    required.prepend("connection");
    return {
        {"name", name},
        {"description", description},
        {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"destructiveHint", !readOnly}, {"openWorldHint", true}}},
        {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties},
                                    {"required", required}, {"additionalProperties", false}}}
    };
}

bool validTextArg(const QJsonValue &value, int maxLength, bool optional = false) {
    return (optional && value.isUndefined()) ||
           (value.isString() && value.toString().size() <= maxLength &&
            (optional || !value.toString().trimmed().isEmpty()) &&
            !value.toString().contains(QChar::Null));
}

QJsonObject execResultJson(const SshExecResult &res) {
    return {
        {"stdout", res.stdoutText},
        {"stderr", res.stderrText},
        {"exitStatus", res.exitStatus},
        {"truncated", res.truncated},
        {"cancelled", res.cancelled}
    };
}
} // namespace

bool isAgentSshTool(const QString &name) {
    return isAgentSshWriteTool(name) ||
           name == "quesail_ssh_ls" || name == "quesail_ssh_read_file" || name == "quesail_ssh_inspect";
}

bool isAgentSshWriteTool(const QString &name) {
    return name == "quesail_ssh_write_file" || name == "quesail_ssh_manage_path" || name == "quesail_ssh_exec";
}

QJsonArray agentSshTools() {
    return {
        defineSsh("quesail_ssh_ls", "List directory entries on an authorized SSH host via SFTP.",
                  {{"path", strProp("Remote directory path (default '.')", 2048)},
                   {"filter", strProp("Optional entry name substring", 256)},
                   {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 200}, {"default", 100}}}},
                  {}, true),
        defineSsh("quesail_ssh_read_file", "Read a bounded file over SFTP from an authorized SSH host.",
                  {{"path", strProp("Remote file path", 2048)},
                   {"maxBytes", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 262144}, {"default", 65536}}}},
                  {"path"}, true),
        defineSsh("quesail_ssh_inspect", "Run read-only server diagnostics over SSH (system, processes, systemd, docker, disk, memory, network, resolv, or find_files).",
                  {{"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{
                        "system", "processes", "systemd", "docker", "disk", "memory", "network", "resolv", "find_files"}}}},
                   {"path", strProp("Root path for find_files (default '.')", 2048)},
                   {"pattern", strProp("Filename glob for find_files", 256)},
                   {"contentPattern", strProp("Text search pattern for find_files", 256)},
                   {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 200}, {"default", 50}}}},
                  {"kind"}, true),
        defineSsh("quesail_ssh_write_file", "Create or overwrite a remote file over SFTP on an authorized SSH host. Requires Data Write or Full Access.",
                  {{"path", strProp("Remote file path", 2048)},
                   {"content", strProp("UTF-8 file content", 262144)},
                   {"contentBase64", strProp("Base64-encoded binary content (mutually exclusive with content)", 350000)},
                   {"permissions", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 4095}}}},
                  {"path"}, false),
        defineSsh("quesail_ssh_manage_path", "Create a directory, rename/move, change permissions, or remove a path over SFTP. Removing paths requires Full Access.",
                  {{"operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"mkdir", "rename", "remove", "chmod"}}}},
                   {"path", strProp("Target remote path", 2048)},
                   {"destination", strProp("Destination path for rename", 2048)},
                   {"directory", QJsonObject{{"type", "boolean"}}},
                   {"permissions", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 4095}}}},
                  {"operation", "path"}, false),
        defineSsh("quesail_ssh_exec", "Execute an arbitrary shell command on an authorized SSH host. Requires Full Access.",
                  {{"command", strProp("Shell command to execute", 16000)},
                   {"maxBytes", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 524288}, {"default", 131072}}}},
                  {"command"}, false)
    };
}

AgentToolResult runAgentSshTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                const Cancellation &external, const ConnectionProfile *runtime, int timeoutSeconds) {
    if (!isAgentSshTool(name))
        return fail("UNKNOWN_TOOL", "Unknown SSH tool.");
    if (!sshAvailable())
        return fail("SSH_UNAVAILABLE", "This Quesail build does not include libssh2 support.");

    const bool ls = name == "quesail_ssh_ls";
    const bool readFile = name == "quesail_ssh_read_file";
    const bool inspect = name == "quesail_ssh_inspect";
    const bool writeFile = name == "quesail_ssh_write_file";
    const bool managePath = name == "quesail_ssh_manage_path";
    const bool exec = name == "quesail_ssh_exec";

    QStringList allowed{"connection"};
    if (ls) allowed << "path" << "filter" << "limit";
    else if (readFile) allowed << "path" << "maxBytes";
    else if (inspect) allowed << "kind" << "path" << "pattern" << "contentPattern" << "limit";
    else if (writeFile) allowed << "path" << "content" << "contentBase64" << "permissions";
    else if (managePath) allowed << "operation" << "path" << "destination" << "directory" << "permissions";
    else if (exec) allowed << "command" << "maxBytes";

    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!allowed.contains(it.key()))
            return fail("INVALID_ARGUMENTS", "Unrecognized argument supplied to SSH tool.");

    if (!validTextArg(arguments.value("connection"), 256))
        return fail("INVALID_ARGUMENTS", "Choose an SSH connection from quesail_connections.");
    if ((readFile || writeFile || managePath) && !validTextArg(arguments.value("path"), 2048))
        return fail("INVALID_ARGUMENTS", "Provide a valid remote path.");
    if ((ls || inspect) && !validTextArg(arguments.value("path"), 2048, true))
        return fail("INVALID_ARGUMENTS", "Invalid remote path.");
    if (exec && !validTextArg(arguments.value("command"), 16000))
        return fail("INVALID_ARGUMENTS", "Provide a non-empty shell command.");

    const auto id = arguments.value("connection").toString();
    const auto policy = loadAgentPolicy(workspace);
    if (policy.isEmpty())
        return fail("ACCESS_DENIED", "Authorize the SSH connection in Quesail.");
    const auto profiles = ProfileStore(workspace).load();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&id](const auto &p) { return p.id == id; });
    if (selected == profiles.cend() || !agentIsSshDriver(selected->driver))
        return fail("ACCESS_DENIED", "The target is not an authorized SSH connection.");

    const auto permission = agentPermission(policy, *selected);
    if (permission == AgentPermission::Disabled)
        return fail("ACCESS_DENIED", "The workspace did not authorize this SSH connection.");

    const auto op = arguments.value("operation").toString();
    if ((readFile || inspect) && !agentAllowsRead(permission))
        return fail("QUERY_NOT_ALLOWED", "Read-Only or higher permission is required to read files or inspect the host.");
    if (isAgentSshWriteTool(name)) {
        if (selected->readOnly || selected->ssh.environment == SshEnvironment::Production)
            return fail("WRITE_NOT_ALLOWED", "The active SSH connection is read-only or protected by production mode.");
        const bool requiresFull = exec || (managePath && op == "remove");
        if (permission < (requiresFull ? AgentPermission::FullAccess : AgentPermission::DataWrite))
            return fail("WRITE_NOT_ALLOWED", requiresFull
                ? QStringLiteral("Full Access permission is required for this SSH operation.")
                : QStringLiteral("Data Write or Full Access permission is required for this SSH operation."));
    }

    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (!selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return fail("SSH_RUNTIME_REQUIRED", "Open the jump-host SSH connection in Quesail's desktop Agent first.");
    if (!runtimeReady && selected->ssh.authentication == SshAuthentication::Password &&
        !selected->ssh.savePassword && selected->ssh.password.isEmpty() &&
        selected->credentialSource != CredentialSource::Passwordless)
        return fail("CREDENTIALS_REQUIRED", "Save SSH credentials or configure key/agent authentication in Quesail.");

    auto profile = runtimeReady ? *runtime : resolveCredentials(*selected);
    profile.advanced.connectTimeout = qMin(5, timeoutSeconds);
    profile.advanced.readTimeout = timeoutSeconds;
    profile.advanced.writeTimeout = timeoutSeconds;
    const auto cancel = external ? external : std::make_shared<std::atomic_bool>(false);

    try {
        auto session = openSshSession(profile, cancel);
        if (ls) {
            const auto path = arguments.value("path").toString(".");
            const auto filter = arguments.value("filter").toString();
            const int limit = arguments.value("limit").toInt(100);
            if (limit < 1 || limit > 200)
                return fail("INVALID_ARGUMENTS", "Use a limit between 1 and 200.");
            const auto dir = session->list(path.trimmed().isEmpty() ? QStringLiteral(".") : path);
            QJsonArray entries;
            bool truncated = dir.truncated;
            for (const auto &entry : dir.entries) {
                if (!filter.isEmpty() && !entry.name.contains(filter, Qt::CaseInsensitive))
                    continue;
                if (entries.size() >= limit) {
                    truncated = true;
                    break;
                }
                entries.append(QJsonObject{
                    {"name", entry.name},
                    {"directory", entry.directory},
                    {"symlink", entry.symlink},
                    {"size", double(entry.size)},
                    {"modified", entry.modified.isValid() ? QJsonValue(entry.modified.toUTC().toString(Qt::ISODate)) : QJsonValue::Null},
                    {"permissions", entry.permissions}
                });
            }
            return {QJsonObject{
                {"path", dir.path},
                {"serverBanner", session->serverBanner()},
                {"entries", entries},
                {"truncated", truncated}
            }, {}, {}};
        }

        if (readFile) {
            const auto path = arguments.value("path").toString();
            const int maxBytes = arguments.value("maxBytes").toInt(65536);
            if (maxBytes < 1 || maxBytes > 262144)
                return fail("INVALID_ARGUMENTS", "Use maxBytes between 1 and 262144.");
            const auto snapshot = session->readFile(path);
            const bool truncated = snapshot.content.size() > maxBytes;
            const auto slice = truncated ? snapshot.content.left(maxBytes) : snapshot.content;
            const auto text = QString::fromUtf8(slice);
            const bool binary = slice.contains('\0') || (!truncated && text.toUtf8() != slice);
            QJsonObject out{
                {"path", path},
                {"binary", binary},
                {"size", double(snapshot.content.size())},
                {"truncated", truncated},
                {"modified", double(snapshot.modified)},
                {"permissions", snapshot.permissions}
            };
            if (binary)
                out.insert("contentBase64", QString::fromLatin1(slice.toBase64()));
            else
                out.insert("content", text);
            return {out, {}, {}};
        }

        if (inspect) {
            const auto kind = arguments.value("kind").toString();
            const int limit = arguments.value("limit").toInt(50);
            if (limit < 1 || limit > 200)
                return fail("INVALID_ARGUMENTS", "Use a limit between 1 and 200.");
            QString cmd;
            if (kind == "system") cmd = QStringLiteral("uname -a && uptime");
            else if (kind == "processes") cmd = QStringLiteral("ps aux");
            else if (kind == "systemd") cmd = QStringLiteral("systemctl list-units --type=service --no-pager --no-legend");
            else if (kind == "docker") cmd = QStringLiteral("docker ps --format '{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\\t{{.Ports}}'");
            else if (kind == "disk") cmd = QStringLiteral("df -h");
            else if (kind == "memory") cmd = QStringLiteral("free -m 2>/dev/null || vm_stat");
            else if (kind == "network") cmd = QStringLiteral("ss -tulpn 2>/dev/null || netstat -an");
            else if (kind == "resolv") cmd = QStringLiteral("cat /etc/resolv.conf");
            else if (kind == "find_files") {
                const auto root = arguments.value("path").toString(".");
                const auto pattern = arguments.value("pattern").toString();
                const auto contentPattern = arguments.value("contentPattern").toString();
                cmd = serverFileSearchCommand(root.isEmpty() ? QStringLiteral(".") : root, pattern, contentPattern);
            } else {
                return fail("INVALID_ARGUMENTS", "Choose a valid inspect kind.");
            }
            const auto res = session->execCommand(cmd, cancel, 262144);
            auto out = execResultJson(res);
            out.insert("kind", kind);
            if (kind == "processes") {
                QJsonArray items;
                for (const auto &p : parsePsAuxOutput(res.stdoutText)) {
                    if (items.size() >= limit) break;
                    items.append(QJsonObject{{"user", p.user}, {"pid", p.pid}, {"cpu", p.cpu}, {"mem", p.mem}, {"stat", p.stat}, {"command", p.command}});
                }
                out.insert("items", items);
            } else if (kind == "systemd") {
                QJsonArray items;
                for (const auto &u : parseSystemdUnitsOutput(res.stdoutText)) {
                    if (items.size() >= limit) break;
                    items.append(QJsonObject{{"unit", u.unit}, {"load", u.load}, {"active", u.active}, {"sub", u.sub}, {"description", u.description}});
                }
                out.insert("items", items);
            } else if (kind == "docker") {
                QJsonArray items;
                for (const auto &c : parseDockerPsOutput(res.stdoutText)) {
                    if (items.size() >= limit) break;
                    items.append(QJsonObject{{"id", c.id}, {"name", c.name}, {"image", c.image}, {"status", c.status}, {"ports", c.ports}});
                }
                out.insert("items", items);
            } else if (kind == "resolv") {
                QJsonArray items;
                for (const auto &entry : parseResolvConf(res.stdoutText)) {
                    if (items.size() >= limit) break;
                    items.append(QJsonObject{{"key", entry.first}, {"value", entry.second}});
                }
                out.insert("items", items);
            }
            return {out, {}, {}};
        }

        if (writeFile) {
            const bool hasText = arguments.contains("content");
            const bool hasBase64 = arguments.contains("contentBase64");
            if (hasText == hasBase64)
                return fail("INVALID_ARGUMENTS", "Provide exactly one of content or contentBase64.");
            QByteArray bytes;
            if (hasText) {
                if (!arguments.value("content").isString() || arguments.value("content").toString().size() > 262144)
                    return fail("INVALID_ARGUMENTS", "content must be a string up to 262144 characters.");
                bytes = arguments.value("content").toString().toUtf8();
            } else {
                const auto encoded = arguments.value("contentBase64");
                if (!encoded.isString() || encoded.toString().size() > 350000)
                    return fail("INVALID_ARGUMENTS", "contentBase64 must be a base64 string within limits.");
                const auto rawBase64 = encoded.toString().toLatin1();
                bytes = QByteArray::fromBase64(rawBase64, QByteArray::AbortOnBase64DecodingErrors);
                if (bytes.isEmpty() && !rawBase64.trimmed().isEmpty())
                    return fail("INVALID_ARGUMENTS", "Invalid base64 content.");
            }
            const auto path = arguments.value("path").toString();
            SftpFileSnapshot saved;
            const auto conflict = session->saveFile(path, bytes, std::nullopt, &saved);
            if (conflict)
                return fail("CONCURRENT_MODIFICATION", "The remote file changed concurrently during save.");
            if (arguments.contains("permissions")) {
                const auto perm = arguments.value("permissions");
                if (!perm.isDouble() || perm.toInt(-1) < 0 || perm.toInt(-1) > 4095 || perm.toInt() != perm.toDouble())
                    return fail("INVALID_ARGUMENTS", "permissions must be an integer between 0 and 4095.");
                session->setPermissions(path, saved.permissions, perm.toInt());
                saved.permissions = perm.toInt();
            }
            return {QJsonObject{
                {"path", path},
                {"bytesWritten", double(bytes.size())},
                {"modified", double(saved.modified)},
                {"permissions", saved.permissions}
            }, {}, {}};
        }

        if (managePath) {
            const auto path = arguments.value("path").toString();
            if (op == "mkdir") {
                session->mkdir(path);
                return {QJsonObject{{"state", "created"}, {"path", path}}, {}, {}};
            }
            if (op == "rename") {
                if (!validTextArg(arguments.value("destination"), 2048))
                    return fail("INVALID_ARGUMENTS", "Provide a valid destination path.");
                const auto dest = arguments.value("destination").toString();
                session->rename(path, dest);
                return {QJsonObject{{"state", "renamed"}, {"path", path}, {"destination", dest}}, {}, {}};
            }
            if (op == "remove") {
                const bool dir = arguments.value("directory").toBool(false);
                session->remove(path, dir);
                return {QJsonObject{{"state", "removed"}, {"path", path}, {"directory", dir}}, {}, {}};
            }
            if (op == "chmod") {
                const auto perm = arguments.value("permissions");
                if (!perm.isDouble() || perm.toInt(-1) < 0 || perm.toInt(-1) > 4095 || perm.toInt() != perm.toDouble())
                    return fail("INVALID_ARGUMENTS", "permissions must be an integer between 0 and 4095.");
                session->setPermissions(path, -1, perm.toInt());
                return {QJsonObject{{"state", "chmod"}, {"path", path}, {"permissions", perm.toInt()}}, {}, {}};
            }
            return fail("INVALID_ARGUMENTS", "Choose mkdir, rename, remove, or chmod.");
        }

        // quesail_ssh_exec
        const int maxBytes = arguments.value("maxBytes").toInt(131072);
        if (maxBytes < 1 || maxBytes > 524288)
            return fail("INVALID_ARGUMENTS", "Use maxBytes between 1 and 524288.");
        const auto res = session->execCommand(arguments.value("command").toString(), cancel, maxBytes);
        return {execResultJson(res), {}, {}};
    } catch (const std::exception &err) {
        if (cancel->load())
            return fail("TIMEOUT", "The SSH operation timed out or was cancelled.");
        return fail("SSH_ERROR", QString::fromUtf8(err.what()).left(600));
    }
}
} // namespace quesail
