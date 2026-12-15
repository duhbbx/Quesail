#include "quesail/server_tools.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QVector>
#include <stdexcept>

namespace quesail {
namespace {

QString stripInlineComment(const QString &line) {
    bool inSingle = false;
    bool inDouble = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (c == '\'' && !inDouble) inSingle = !inSingle;
        else if (c == '"' && !inSingle) inDouble = !inDouble;
        else if (c == '\\' && (inSingle || inDouble) && i + 1 < line.size()) ++i;
        else if (c == '#' && !inSingle && !inDouble) return line.left(i);
    }
    return line;
}

QString unquoteValue(QString v) {
    v = v.trimmed();
    if (v.size() >= 2 && ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith('\'') && v.endsWith('\''))))
        return v.mid(1, v.size() - 2);
    return v;
}

} // namespace

NginxConfigSummary parseNginxConfig(const QString &text) {
    NginxConfigSummary summary;
    QVector<int> openBraceLines;
    bool inSingle = false;
    bool inDouble = false;
    bool inComment = false;
    int lineNo = 1;
    QString currentToken;

    const auto finishToken = [&](QString token, int ln) {
        token = token.trimmed();
        if (token.isEmpty()) return;
        const QStringList parts = token.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (parts.isEmpty()) return;
        const QString directive = parts.first();
        if (directive == QStringLiteral("listen") && parts.size() >= 2) {
            const QString val = parts.mid(1).join(' ');
            if (!summary.listens.contains(val)) summary.listens.append(val);
        } else if (directive == QStringLiteral("server_name") && parts.size() >= 2) {
            for (qsizetype j = 1; j < parts.size(); ++j)
                if (!summary.servers.contains(parts.at(j)))
                    summary.servers.append(parts.at(j));
        } else if (directive == QStringLiteral("upstream") && parts.size() >= 2) {
            if (!summary.upstreams.contains(parts.at(1)))
                summary.upstreams.append(parts.at(1));
        }
        Q_UNUSED(ln);
    };

    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == '\n') {
            inComment = false;
            ++lineNo;
            currentToken.append(' ');
            continue;
        }
        if (inComment) continue;
        if (ch == '#' && !inSingle && !inDouble) {
            inComment = true;
            continue;
        }
        if ((ch == '"' || ch == '\'') && i > 0 && text.at(i - 1) == '\\') {
            currentToken.append(ch);
            continue;
        }
        if (ch == '\'' && !inDouble) {
            inSingle = !inSingle;
            currentToken.append(ch);
            continue;
        }
        if (ch == '"' && !inSingle) {
            inDouble = !inDouble;
            currentToken.append(ch);
            continue;
        }
        if (inSingle || inDouble) {
            currentToken.append(ch);
            continue;
        }
        if (ch == '{') {
            openBraceLines.append(lineNo);
            finishToken(currentToken, lineNo);
            currentToken.clear();
        } else if (ch == '}') {
            const QString leftover = currentToken.trimmed();
            if (!leftover.isEmpty()) {
                summary.diagnostics.append({lineNo, QStringLiteral("error"),
                    quesail::trText(QStringLiteral("'}' 前的指令缺少分号 ';'：%1")).arg(leftover.left(40))});
                currentToken.clear();
            }
            if (openBraceLines.isEmpty()) {
                summary.diagnostics.append({lineNo, QStringLiteral("error"),
                    QStringLiteral("多余的右花括号 '}'")});
            } else {
                openBraceLines.pop_back();
            }
        } else if (ch == ';') {
            finishToken(currentToken, lineNo);
            currentToken.clear();
        } else {
            currentToken.append(ch);
        }
    }

    if (inSingle || inDouble) {
        summary.diagnostics.append({lineNo, QStringLiteral("error"), QStringLiteral("存在未闭合的引号")});
    }
    if (!currentToken.trimmed().isEmpty()) {
        summary.diagnostics.append({lineNo, QStringLiteral("error"),
            quesail::trText(QStringLiteral("末尾指令缺少分号 ';'：%1")).arg(currentToken.trimmed().left(40))});
    }
    for (int ln : openBraceLines) {
        summary.diagnostics.append({ln, QStringLiteral("error"), QStringLiteral("左花括号 '{' 未闭合")});
    }
    return summary;
}

SystemdUnitSummary parseSystemdUnit(const QString &text) {
    SystemdUnitSummary summary;
    static const QSet<QString> knownSections{
        QStringLiteral("Unit"), QStringLiteral("Service"), QStringLiteral("Socket"),
        QStringLiteral("Timer"), QStringLiteral("Mount"), QStringLiteral("Automount"),
        QStringLiteral("Swap"), QStringLiteral("Target"), QStringLiteral("Path"),
        QStringLiteral("Slice"), QStringLiteral("Install")
    };
    const QStringList lines = text.split('\n');
    QString currentSection;
    bool hasService = false;

    for (int i = 0; i < lines.size(); ++i) {
        const int lineNo = i + 1;
        QString raw = lines.at(i).trimmed();
        if (raw.isEmpty() || raw.startsWith('#') || raw.startsWith(';'))
            continue;
        if (raw.startsWith('[')) {
            if (!raw.endsWith(']') || raw.size() < 3) {
                summary.diagnostics.append({lineNo, QStringLiteral("error"),
                    quesail::trText(QStringLiteral("Systemd 节标题语法无效：%1")).arg(raw)});
                continue;
            }
            currentSection = raw.mid(1, raw.size() - 2).trimmed();
            if (!summary.sections.contains(currentSection))
                summary.sections.append(currentSection);
            if (currentSection == QStringLiteral("Service"))
                hasService = true;
            if (!knownSections.contains(currentSection)) {
                summary.diagnostics.append({lineNo, QStringLiteral("warning"),
                    quesail::trText(QStringLiteral("非常见 Systemd 节名：[%1]")).arg(currentSection)});
            }
            continue;
        }
        if (currentSection.isEmpty()) {
            summary.diagnostics.append({lineNo, QStringLiteral("error"),
                QStringLiteral("配置项位于任何 [Section] 之外")});
            continue;
        }
        const qsizetype eq = raw.indexOf('=');
        if (eq <= 0) {
            summary.diagnostics.append({lineNo, QStringLiteral("error"),
                quesail::trText(QStringLiteral("配置行缺少 '=' 赋值符号：%1")).arg(raw.left(40))});
            continue;
        }
        const QString key = raw.left(eq).trimmed();
        const QString val = raw.mid(eq + 1).trimmed();
        if (currentSection == QStringLiteral("Unit") && key == QStringLiteral("Description"))
            summary.description = val;
        else if (currentSection == QStringLiteral("Service") && key == QStringLiteral("ExecStart"))
            summary.execStart = val;
        else if (currentSection == QStringLiteral("Service") && key == QStringLiteral("Type"))
            summary.serviceType = val;
    }

    if (summary.sections.isEmpty()) {
        summary.diagnostics.append({1, QStringLiteral("error"), QStringLiteral("未找到有效的 Systemd [Unit]/[Service] 节")});
    } else if (hasService && summary.execStart.isEmpty() && summary.serviceType != QStringLiteral("oneshot")) {
        summary.diagnostics.append({1, QStringLiteral("warning"), QStringLiteral("[Service] 节未配置 ExecStart")});
    }
    return summary;
}

FrpConfigSummary parseFrpConfig(const QString &text) {
    FrpConfigSummary summary;
    const QStringList lines = text.split('\n');
    bool sawTomlArrayTable = false;
    bool sawEqualsString = false;

    for (int i = 0; i < lines.size(); ++i) {
        const int lineNo = i + 1;
        const QString raw = stripInlineComment(lines.at(i)).trimmed();
        if (raw.isEmpty()) continue;

        if (raw.startsWith(QStringLiteral("[[")) && raw.endsWith(QStringLiteral("]]"))) {
            sawTomlArrayTable = true;
            const QString header = raw.mid(2, raw.size() - 4).trimmed();
            if (header.isEmpty()) {
                summary.diagnostics.append({lineNo, QStringLiteral("error"), QStringLiteral("TOML 数组表名不能为空")});
            } else {
                summary.proxies.append(header);
            }
            continue;
        }
        if (raw.startsWith('[')) {
            if (!raw.endsWith(']') || raw.size() < 3) {
                summary.diagnostics.append({lineNo, QStringLiteral("error"), quesail::trText(QStringLiteral("FRP 节标题未闭合：%1")).arg(raw)});
                continue;
            }
            const QString sec = raw.mid(1, raw.size() - 2).trimmed();
            if (sec != QStringLiteral("common") && !sec.contains('.'))
                summary.proxies.append(sec);
            continue;
        }

        const qsizetype eq = raw.indexOf('=');
        if (eq <= 0) {
            summary.diagnostics.append({lineNo, QStringLiteral("error"),
                QStringLiteral("FRP 配置行格式无效，应为 key = value")});
            continue;
        }
        const QString key = raw.left(eq).trimmed();
        const QString rawVal = raw.mid(eq + 1).trimmed();
        if (rawVal.startsWith('"') || rawVal.startsWith('\'') || rawVal.startsWith('['))
            sawEqualsString = true;
        const QString val = unquoteValue(rawVal);

        if (key == QStringLiteral("serverAddr") || key == QStringLiteral("server_addr"))
            summary.serverAddr = val;
        else if (key == QStringLiteral("serverPort") || key == QStringLiteral("server_port") ||
                 key == QStringLiteral("bindPort") || key == QStringLiteral("bind_port")) {
            bool ok = false;
            const int port = val.toInt(&ok);
            if (!ok || port < 1 || port > 65535)
                summary.diagnostics.append({lineNo, QStringLiteral("error"), quesail::trText(QStringLiteral("FRP 端口号无效：%1")).arg(val)});
            else
                summary.bindOrServerPort = port;
        } else if (key == QStringLiteral("name") && !val.isEmpty()) {
            if (!summary.proxies.contains(val))
                summary.proxies.append(val);
        }
    }

    summary.format = (sawTomlArrayTable || sawEqualsString) ? QStringLiteral("toml") : QStringLiteral("ini");
    return summary;
}

QVector<ServerProcessInfo> parsePsAuxOutput(const QString &text) {
    QVector<ServerProcessInfo> rows;
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    const QStringList lines = text.split('\n', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || (i == 0 && line.startsWith(QStringLiteral("USER"))))
            continue;
        const QStringList cols = line.split(ws, Qt::SkipEmptyParts);
        if (cols.size() < 11) continue;
        rows.append({
            cols.at(0),
            cols.at(1),
            cols.at(2),
            cols.at(3),
            cols.at(7),
            cols.mid(10).join(' ')
        });
    }
    return rows;
}

QVector<SystemdUnitInfo> parseSystemdUnitsOutput(const QString &text) {
    QVector<SystemdUnitInfo> rows;
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    for (const QString &rawLine : text.split('\n', Qt::SkipEmptyParts)) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QStringLiteral("UNIT ")))
            continue;
        const QStringList cols = line.split(ws, Qt::SkipEmptyParts);
        if (cols.size() < 4) continue;
        rows.append({
            cols.at(0),
            cols.at(1),
            cols.at(2),
            cols.at(3),
            cols.mid(4).join(' ')
        });
    }
    return rows;
}

QVector<DockerContainerInfo> parseDockerPsOutput(const QString &text) {
    QVector<DockerContainerInfo> rows;
    for (const QString &rawLine : text.split('\n', Qt::SkipEmptyParts)) {
        const QStringList cols = rawLine.split('\t');
        if (cols.size() < 4) continue;
        rows.append({
            cols.value(0).trimmed(),
            cols.value(1).trimmed(),
            cols.value(2).trimmed(),
            cols.value(3).trimmed(),
            cols.value(4).trimmed()
        });
    }
    return rows;
}

QVector<QPair<QString, QString>> parseResolvConf(const QString &text) {
    QVector<QPair<QString, QString>> entries;
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    for (const QString &rawLine : text.split('\n')) {
        const QString cleaned = stripInlineComment(rawLine).trimmed();
        if (cleaned.isEmpty()) continue;
        const QStringList parts = cleaned.split(ws, Qt::SkipEmptyParts);
        if (parts.size() >= 2)
            entries.append({parts.first(), parts.mid(1).join(' ')});
    }
    return entries;
}

QString posixShellQuote(const QString &arg) {
    if (arg.contains(QChar::Null))
        throw std::runtime_error("命令参数包含非法空字符");
    QString out = arg;
    out.replace(QStringLiteral("'"), QStringLiteral("'\"'\"'"));
    return QStringLiteral("'") + out + QStringLiteral("'");
}

QString serverFileSearchCommand(const QString &rootPath, const QString &nameGlob, const QString &contentPattern) {
    const QString root = rootPath.trimmed().isEmpty() ? QStringLiteral("/") : rootPath.trimmed();
    const QString glob = nameGlob.trimmed().isEmpty() ? QStringLiteral("*") : nameGlob.trimmed();
    QString cmd = QStringLiteral("find ") + posixShellQuote(root) +
                  QStringLiteral(" -maxdepth 6 -type f -name ") + posixShellQuote(glob);
    if (!contentPattern.trimmed().isEmpty()) {
        cmd += QStringLiteral(" -exec grep -Ilm 1 -F -- ") + posixShellQuote(contentPattern.trimmed()) +
               QStringLiteral(" {} +");
    }
    cmd += QStringLiteral(" 2>/dev/null | head -n 200");
    return cmd;
}

QString systemdActionCommand(const QString &unitName, const QString &action) {
    static const QRegularExpression validUnit(QStringLiteral("^[A-Za-z0-9_.@-]+$"));
    static const QSet<QString> allowedActions{
        QStringLiteral("start"), QStringLiteral("stop"), QStringLiteral("restart"),
        QStringLiteral("reload"), QStringLiteral("status")
    };
    const QString unit = unitName.trimmed();
    const QString op = action.trimmed().toLower();
    if (!validUnit.match(unit).hasMatch())
        throw std::runtime_error("Systemd 服务单元名称无效");
    if (!allowedActions.contains(op))
        throw std::runtime_error("不支持的 Systemd 操作");
    return QStringLiteral("systemctl ") + op + QStringLiteral(" ") + posixShellQuote(unit) + QStringLiteral(" --no-pager");
}

QString dockerActionCommand(const QString &containerId, const QString &action) {
    static const QRegularExpression validId(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    static const QSet<QString> allowedActions{
        QStringLiteral("start"), QStringLiteral("stop"), QStringLiteral("restart")
    };
    const QString cid = containerId.trimmed();
    const QString op = action.trimmed().toLower();
    if (!validId.match(cid).hasMatch())
        throw std::runtime_error("Docker 容器名称或 ID 无效");
    if (!allowedActions.contains(op))
        throw std::runtime_error("不支持的 Docker 容器操作");
    return QStringLiteral("docker ") + op + QStringLiteral(" ") + posixShellQuote(cid);
}

namespace {

bool containsPrivilegeFailure(const QString &text) {
    const QString lower = text.toLower();
    return lower.contains(QStringLiteral("permission denied")) ||
           lower.contains(QStringLiteral("must be root")) ||
           lower.contains(QStringLiteral("need to be root")) ||
           lower.contains(QStringLiteral("operation not permitted")) ||
           lower.contains(QStringLiteral("you need to perform this command as root")) ||
           lower.contains(QStringLiteral("authorizationfailed")) ||
           lower.contains(QStringLiteral("are you root"));
}

QHash<QString, QString> splitMarkedSections(const QString &text, const QString &markerPrefix) {
    QHash<QString, QString> sections;
    QString currentKey;
    QStringList buffer;
    for (const QString &line : text.split('\n')) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(markerPrefix) && trimmed.endsWith(QStringLiteral("==="))) {
            if (!currentKey.isEmpty())
                sections[currentKey] = buffer.join('\n');
            currentKey = trimmed.mid(markerPrefix.size(), trimmed.size() - markerPrefix.size() - 3);
            buffer.clear();
            continue;
        }
        if (!currentKey.isEmpty())
            buffer.append(line);
    }
    if (!currentKey.isEmpty())
        sections[currentKey] = buffer.join('\n');
    return sections;
}

} // namespace

QString serverDnsInspectCommand() {
    return QStringLiteral(
        "echo '===QUESAIL_DNS_RESOLV==='; "
        "cat /etc/resolv.conf 2>&1 || true; "
        "if command -v resolvectl >/dev/null 2>&1; then "
        "echo '===QUESAIL_DNS_RESOLVECTL==='; resolvectl status 2>&1 | head -n 120; "
        "elif command -v systemd-resolve >/dev/null 2>&1; then "
        "echo '===QUESAIL_DNS_RESOLVECTL==='; systemd-resolve --status 2>&1 | head -n 120; "
        "fi; "
        "if command -v scutil >/dev/null 2>&1; then "
        "echo '===QUESAIL_DNS_SCUTIL==='; scutil --dns 2>&1 | head -n 160; "
        "fi");
}

QVector<DnsEntryInfo> parseDnsInspectOutput(const QString &text) {
    QVector<DnsEntryInfo> out;
    const auto sections = splitMarkedSections(text, QStringLiteral("===QUESAIL_DNS_"));
    if (sections.isEmpty()) {
        for (const auto &pair : parseResolvConf(text))
            out.append({QStringLiteral("/etc/resolv.conf"), pair.first, pair.second, {}});
        return out;
    }

    if (const QString resolv = sections.value(QStringLiteral("RESOLV")); !resolv.trimmed().isEmpty()) {
        for (const auto &pair : parseResolvConf(resolv))
            out.append({QStringLiteral("/etc/resolv.conf"), pair.first, pair.second, {}});
    }

    if (const QString rctl = sections.value(QStringLiteral("RESOLVECTL")); !rctl.trimmed().isEmpty()) {
        QString scope = QStringLiteral("Global");
        static const QRegularExpression linkRe(QStringLiteral("^Link\\s+\\d+\\s+\\(([^)]+)\\)"));
        for (const QString &raw : rctl.split('\n')) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            if (line == QStringLiteral("Global")) {
                scope = QStringLiteral("Global");
                continue;
            }
            if (const auto m = linkRe.match(line); m.hasMatch()) {
                scope = m.captured(1);
                continue;
            }
            const qsizetype colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            const QString key = line.left(colon).trimmed();
            const QString val = line.mid(colon + 1).trimmed();
            if (val.isEmpty())
                continue;
            if (key.contains(QStringLiteral("DNS Servers"), Qt::CaseInsensitive) ||
                key.contains(QStringLiteral("Current DNS Server"), Qt::CaseInsensitive) ||
                key.contains(QStringLiteral("DNS Domain"), Qt::CaseInsensitive) ||
                key.contains(QStringLiteral("DNSSEC"), Qt::CaseInsensitive)) {
                out.append({QStringLiteral("resolvectl"), key, val, scope});
            }
        }
    }

    if (const QString scutil = sections.value(QStringLiteral("SCUTIL")); !scutil.trimmed().isEmpty()) {
        QString resolver;
        static const QRegularExpression resolverRe(QStringLiteral("^resolver\\s+#(\\d+).*$"));
        static const QRegularExpression nsRe(QStringLiteral("^nameserver\\[\\d+\\]\\s*:\\s*(.+)$"));
        for (const QString &raw : scutil.split('\n')) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            if (const auto m = resolverRe.match(line); m.hasMatch()) {
                resolver = QStringLiteral("resolver #") + m.captured(1);
                continue;
            }
            if (const auto m = nsRe.match(line); m.hasMatch()) {
                out.append({QStringLiteral("scutil"), QStringLiteral("nameserver"),
                            m.captured(1).trimmed(), resolver});
                continue;
            }
            const qsizetype colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            const QString key = line.left(colon).trimmed();
            const QString val = line.mid(colon + 1).trimmed();
            if (key == QStringLiteral("domain") || key.startsWith(QStringLiteral("search domain")))
                out.append({QStringLiteral("scutil"), key, val, resolver});
        }
    }
    return out;
}

QString serverFirewallInspectCommand() {
    return QStringLiteral(
        "if command -v ufw >/dev/null 2>&1; then "
        "echo '===QUESAIL_FW_UFW==='; ufw status verbose 2>&1 || true; "
        "elif command -v firewall-cmd >/dev/null 2>&1; then "
        "echo '===QUESAIL_FW_FIREWALLD==='; firewall-cmd --state 2>&1 || true; firewall-cmd --list-all 2>&1 || true; "
        "elif command -v nft >/dev/null 2>&1; then "
        "echo '===QUESAIL_FW_NFT==='; nft list ruleset 2>&1 | head -n 160 || true; "
        "elif command -v iptables >/dev/null 2>&1; then "
        "echo '===QUESAIL_FW_IPTABLES==='; iptables -L -n --line-numbers 2>&1 | head -n 160 || true; "
        "elif [ -x /usr/libexec/ApplicationFirewall/socketfilterfw ]; then "
        "echo '===QUESAIL_FW_MACOS==='; /usr/libexec/ApplicationFirewall/socketfilterfw --getglobalstate 2>&1 || true; "
        "pfctl -s info 2>&1 | head -n 30 || true; "
        "else echo '===QUESAIL_FW_NONE==='; fi");
}

FirewallInspectResult parseFirewallInspectOutput(const QString &text) {
    FirewallInspectResult result;
    const auto sections = splitMarkedSections(text, QStringLiteral("===QUESAIL_FW_"));
    if (containsPrivilegeFailure(text)) {
        result.requiresPrivilege = true;
        result.privilegeHint = QStringLiteral("读取部分防火墙规则需要 root / sudo 权限（Quesail 不保存 sudo 密码，请在 SSH 终端手动提权执行）。");
    }

    static const QRegularExpression ws(QStringLiteral("\\s+"));
    if (sections.contains(QStringLiteral("UFW"))) {
        result.backend = QStringLiteral("ufw");
        const QString body = sections.value(QStringLiteral("UFW"));
        bool inRules = false;
        for (const QString &raw : body.split('\n')) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            if (line.startsWith(QStringLiteral("Status:"), Qt::CaseInsensitive)) {
                result.status = line.mid(7).trimmed();
                continue;
            }
            if (line.startsWith(QStringLiteral("--"))) {
                inRules = true;
                continue;
            }
            if (!inRules || line.startsWith(QStringLiteral("To ")))
                continue;
            const QStringList cols = line.split(QRegularExpression(QStringLiteral("\\s{2,}")), Qt::SkipEmptyParts);
            if (cols.size() >= 3) {
                result.rules.append({QStringLiteral("ufw"), QStringLiteral("default"),
                                     cols.at(0), cols.at(1), cols.at(2), cols.mid(3).join(' ')});
            }
        }
        return result;
    }

    if (sections.contains(QStringLiteral("FIREWALLD"))) {
        result.backend = QStringLiteral("firewalld");
        const QString body = sections.value(QStringLiteral("FIREWALLD"));
        QString currentZone = QStringLiteral("default");
        for (const QString &raw : body.split('\n')) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            if (line == QStringLiteral("running") || line == QStringLiteral("not running")) {
                result.status = line;
                continue;
            }
            if (!raw.startsWith(' ') && !raw.startsWith('\t')) {
                currentZone = line.section(' ', 0, 0);
                continue;
            }
            const qsizetype colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            const QString key = line.left(colon).trimmed();
            const QString val = line.mid(colon + 1).trimmed();
            if (val.isEmpty())
                continue;
            if (key == QStringLiteral("services") || key == QStringLiteral("ports") ||
                key == QStringLiteral("forward-ports") || key == QStringLiteral("rich rules")) {
                for (const QString &tok : val.split(ws, Qt::SkipEmptyParts))
                    result.rules.append({QStringLiteral("firewalld"), currentZone, tok,
                                         QStringLiteral("ALLOW"), QStringLiteral("any"), key});
            }
        }
        return result;
    }

    if (sections.contains(QStringLiteral("IPTABLES"))) {
        result.backend = QStringLiteral("iptables");
        const QString body = sections.value(QStringLiteral("IPTABLES"));
        QString chain;
        static const QRegularExpression chainRe(QStringLiteral("^Chain\\s+([A-Za-z0-9_-]+)\\s+\\(([^)]+)\\)"));
        for (const QString &raw : body.split('\n')) {
            const QString line = raw.trimmed();
            if (line.isEmpty() || line.startsWith(QStringLiteral("num ")))
                continue;
            if (const auto m = chainRe.match(line); m.hasMatch()) {
                chain = m.captured(1);
                if (result.status.isEmpty())
                    result.status = m.captured(2);
                continue;
            }
            const QStringList cols = line.split(ws, Qt::SkipEmptyParts);
            if (cols.size() >= 6 && cols.at(0).toInt() > 0) {
                result.rules.append({QStringLiteral("iptables"), chain, cols.at(5),
                                     cols.at(1), cols.at(4), cols.mid(6).join(' ')});
            }
        }
        if (result.status.isEmpty())
            result.status = result.requiresPrivilege ? QStringLiteral("permission-required") : QStringLiteral("loaded");
        return result;
    }

    if (sections.contains(QStringLiteral("NFT"))) {
        result.backend = QStringLiteral("nftables");
        const QString body = sections.value(QStringLiteral("NFT"));
        QString scope;
        for (const QString &raw : body.split('\n')) {
            const QString line = raw.trimmed();
            if (line.startsWith(QStringLiteral("table ")) || line.startsWith(QStringLiteral("chain "))) {
                scope = line.section('{', 0, 0).trimmed();
                continue;
            }
            if (line.contains(QStringLiteral("accept")) || line.contains(QStringLiteral("drop")) ||
                line.contains(QStringLiteral("reject"))) {
                const QString action = line.contains(QStringLiteral("drop")) ? QStringLiteral("DROP")
                    : line.contains(QStringLiteral("reject")) ? QStringLiteral("REJECT")
                    : QStringLiteral("ACCEPT");
                result.rules.append({QStringLiteral("nftables"), scope, line, action, QStringLiteral("any"), {}});
            }
        }
        result.status = result.requiresPrivilege ? QStringLiteral("permission-required") : QStringLiteral("active");
        return result;
    }

    if (sections.contains(QStringLiteral("MACOS"))) {
        result.backend = QStringLiteral("macOS Application Firewall");
        const QString body = sections.value(QStringLiteral("MACOS"));
        for (const QString &raw : body.split('\n')) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            if (line.contains(QStringLiteral("Firewall is enabled"), Qt::CaseInsensitive))
                result.status = QStringLiteral("enabled");
            else if (line.contains(QStringLiteral("Firewall is disabled"), Qt::CaseInsensitive))
                result.status = QStringLiteral("disabled");
            if (line.startsWith(QStringLiteral("Status:")))
                result.rules.append({QStringLiteral("pfctl"), QStringLiteral("pf"), QStringLiteral("state"),
                                     line.mid(7).trimmed(), QStringLiteral("host"), line});
        }
        if (result.status.isEmpty())
            result.status = QStringLiteral("detected");
        return result;
    }

    result.backend = QStringLiteral("none");
    result.status = QStringLiteral("未检测到常见防火墙管理工具");
    return result;
}

QString serverPythonInspectCommand() {
    return QStringLiteral(
        "echo '===QUESAIL_PY_BINS==='; "
        "for b in python3 python pip3 pyenv conda uv; do "
        "p=$(command -v $b 2>/dev/null || true); "
        "if [ -n \"$p\" ]; then v=$($p --version 2>&1 | head -n 1); echo \"$b\\t$p\\t$v\"; fi; "
        "done; "
        "if [ -n \"${VIRTUAL_ENV:-}\" ]; then echo \"venv\\t$VIRTUAL_ENV\\tactive\"; fi; "
        "if command -v pyenv >/dev/null 2>&1; then echo '===QUESAIL_PY_PYENV==='; pyenv versions 2>/dev/null || true; fi; "
        "if command -v conda >/dev/null 2>&1; then echo '===QUESAIL_PY_CONDA==='; conda info --envs 2>/dev/null || true; fi; "
        "echo '===QUESAIL_PY_PIP==='; "
        "if command -v python3 >/dev/null 2>&1; then python3 -m pip list --format=columns 2>/dev/null | head -n 200 || true; "
        "elif command -v pip3 >/dev/null 2>&1; then pip3 list --format=columns 2>/dev/null | head -n 200 || true; fi");
}

PythonInspectResult parsePythonInspectOutput(const QString &text) {
    PythonInspectResult result;
    const auto sections = splitMarkedSections(text, QStringLiteral("===QUESAIL_PY_"));
    static const QRegularExpression ws(QStringLiteral("\\s+"));

    for (const QString &raw : sections.value(QStringLiteral("BINS")).split('\n', Qt::SkipEmptyParts)) {
        const QStringList cols = raw.split('\t');
        if (cols.size() >= 2) {
            const QString kind = cols.at(0) == QStringLiteral("venv") ? QStringLiteral("virtualenv") : QStringLiteral("binary");
            const bool active = (cols.at(0) == QStringLiteral("venv"));
            result.environments.append({cols.at(0), kind, cols.value(2).trimmed(), cols.at(1).trimmed(), active});
        }
    }

    for (const QString &raw : sections.value(QStringLiteral("PYENV")).split('\n', Qt::SkipEmptyParts)) {
        QString line = raw.trimmed();
        if (line.isEmpty())
            continue;
        bool active = false;
        if (line.startsWith('*')) {
            active = true;
            line = line.mid(1).trimmed();
        }
        const QString versionName = line.split(ws, Qt::SkipEmptyParts).value(0);
        if (!versionName.isEmpty())
            result.environments.append({versionName, QStringLiteral("pyenv"), versionName, QStringLiteral("pyenv"), active});
    }

    for (const QString &raw : sections.value(QStringLiteral("CONDA")).split('\n', Qt::SkipEmptyParts)) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        const bool active = line.contains(QStringLiteral(" * ")) || line.startsWith('*');
        QString cleaned = line;
        cleaned.replace('*', ' ');
        const QStringList cols = cleaned.split(ws, Qt::SkipEmptyParts);
        if (cols.size() >= 2)
            result.environments.append({cols.first(), QStringLiteral("conda"), QStringLiteral("conda"), cols.last(), active});
    }

    for (const QString &raw : sections.value(QStringLiteral("PIP")).split('\n', Qt::SkipEmptyParts)) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QStringLiteral("Package ")) || line.startsWith(QStringLiteral("---")))
            continue;
        const QStringList cols = line.split(ws, Qt::SkipEmptyParts);
        if (cols.size() >= 2)
            result.packages.append({cols.at(0), cols.at(1)});
    }
    return result;
}

QString serverUpdatesInspectCommand() {
    return QStringLiteral(
        "echo '===QUESAIL_DISTRO==='; "
        "if [ -f /etc/os-release ]; then grep -E '^(PRETTY_NAME|ID|VERSION_ID)=' /etc/os-release 2>/dev/null; "
        "elif command -v sw_vers >/dev/null 2>&1; then sw_vers 2>/dev/null; fi; "
        "if command -v apt >/dev/null 2>&1; then "
        "echo '===QUESAIL_UPDATES_MGR:apt==='; apt list --upgradable 2>/dev/null | head -n 120 || true; "
        "elif command -v dnf >/dev/null 2>&1; then "
        "echo '===QUESAIL_UPDATES_MGR:dnf==='; dnf check-update -q 2>&1 | head -n 120 || true; "
        "elif command -v yum >/dev/null 2>&1; then "
        "echo '===QUESAIL_UPDATES_MGR:yum==='; yum check-update -q 2>&1 | head -n 120 || true; "
        "elif command -v checkupdates >/dev/null 2>&1; then "
        "echo '===QUESAIL_UPDATES_MGR:pacman==='; checkupdates 2>&1 | head -n 120 || true; "
        "elif command -v brew >/dev/null 2>&1; then "
        "echo '===QUESAIL_UPDATES_MGR:brew==='; brew outdated --verbose 2>&1 | head -n 120 || true; "
        "elif command -v softwareupdate >/dev/null 2>&1; then "
        "echo '===QUESAIL_UPDATES_MGR:softwareupdate==='; softwareupdate -l 2>&1 | head -n 80 || true; "
        "else echo '===QUESAIL_UPDATES_MGR:none==='; fi");
}

SystemUpdatesInspectResult parseSystemUpdatesOutput(const QString &text) {
    SystemUpdatesInspectResult result;
    if (containsPrivilegeFailure(text)) {
        result.requiresPrivilege = true;
        result.privilegeHint = QStringLiteral("刷新仓库索引或安装系统更新通常需要 root / sudo 权限（Quesail 不保存 sudo 密码，请仅在确认后于 SSH 终端执行）。");
    }

    const auto sections = splitMarkedSections(text, QStringLiteral("===QUESAIL_"));
    const QString distroRaw = sections.value(QStringLiteral("DISTRO"));
    for (const QString &raw : distroRaw.split('\n', Qt::SkipEmptyParts)) {
        const QString line = raw.trimmed();
        if (line.startsWith(QStringLiteral("PRETTY_NAME="))) {
            result.distro = unquoteValue(line.mid(12));
            break;
        }
        if (line.startsWith(QStringLiteral("ProductName:")))
            result.distro = line.mid(12).trimmed();
        else if (line.startsWith(QStringLiteral("ProductVersion:")) && !result.distro.isEmpty())
            result.distro += QLatin1Char(' ') + line.mid(15).trimmed();
    }

    QString body;
    for (auto it = sections.cbegin(); it != sections.cend(); ++it) {
        if (it.key().startsWith(QStringLiteral("UPDATES_MGR:"))) {
            result.manager = it.key().mid(12);
            body = it.value();
            break;
        }
    }
    if (result.manager.isEmpty())
        return result;
    static const QRegularExpression ws(QStringLiteral("\\s+"));

    if (result.manager == QStringLiteral("apt")) {
        static const QRegularExpression aptRe(QStringLiteral("^([^/\\s]+)/(\\S+)\\s+(\\S+)\\s+\\S+\\s+\\[upgradable from:\\s+([^\\]]+)\\]"));
        for (const QString &raw : body.split('\n', Qt::SkipEmptyParts)) {
            const QString line = raw.trimmed();
            if (line.startsWith(QStringLiteral("Listing")))
                continue;
            if (const auto m = aptRe.match(line); m.hasMatch())
                result.updates.append({m.captured(1), m.captured(4), m.captured(3), m.captured(2), QStringLiteral("apt")});
        }
    } else if (result.manager == QStringLiteral("dnf") || result.manager == QStringLiteral("yum")) {
        for (const QString &raw : body.split('\n', Qt::SkipEmptyParts)) {
            const QString line = raw.trimmed();
            if (line.isEmpty() || line.startsWith(QStringLiteral("Last metadata")) ||
                line.startsWith(QStringLiteral("Obsoleting")))
                continue;
            const QStringList cols = line.split(ws, Qt::SkipEmptyParts);
            if (cols.size() >= 3 && cols.at(0).contains('.'))
                result.updates.append({cols.at(0), QStringLiteral("-"), cols.at(1), cols.at(2), result.manager});
        }
    } else if (result.manager == QStringLiteral("pacman")) {
        // format: pkg old_ver -> new_ver
        static const QRegularExpression pacRe(QStringLiteral("^(\\S+)\\s+(\\S+)\\s+->\\s+(\\S+)$"));
        for (const QString &raw : body.split('\n', Qt::SkipEmptyParts)) {
            if (const auto m = pacRe.match(raw.trimmed()); m.hasMatch())
                result.updates.append({m.captured(1), m.captured(2), m.captured(3), QStringLiteral("pacman"), QStringLiteral("pacman")});
        }
    } else if (result.manager == QStringLiteral("brew")) {
        static const QRegularExpression brewRe(QStringLiteral("^(\\S+)\\s+\\(([^)]+)\\)\\s+<\\s+(\\S+)"));
        for (const QString &raw : body.split('\n', Qt::SkipEmptyParts)) {
            const QString line = raw.trimmed();
            if (const auto m = brewRe.match(line); m.hasMatch())
                result.updates.append({m.captured(1), m.captured(2), m.captured(3), QStringLiteral("homebrew"), QStringLiteral("brew")});
        }
    } else if (result.manager == QStringLiteral("softwareupdate")) {
        for (const QString &raw : body.split('\n', Qt::SkipEmptyParts)) {
            const QString line = raw.trimmed();
            if (line.startsWith(QStringLiteral("* Label:")))
                result.updates.append({line.mid(8).trimmed(), QStringLiteral("-"), QStringLiteral("available"),
                                       QStringLiteral("Apple"), QStringLiteral("softwareupdate")});
        }
    }
    return result;
}

QVector<ServerFileSearchEntry> parseServerFileSearchOutput(const QString &text) {
    QVector<ServerFileSearchEntry> entries;
    for (const QString &raw : text.split('\n', Qt::SkipEmptyParts)) {
        const QString path = raw.trimmed();
        if (path.isEmpty())
            continue;
        const qsizetype slash = path.lastIndexOf('/');
        const QString dir = slash > 0 ? path.left(slash) : (slash == 0 ? QStringLiteral("/") : QStringLiteral("."));
        const QString name = slash >= 0 ? path.mid(slash + 1) : path;
        entries.append({path, dir, name});
    }
    return entries;
}

} // namespace quesail
