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

} // namespace quesail
