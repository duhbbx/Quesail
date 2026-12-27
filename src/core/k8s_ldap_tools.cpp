#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QUrl>

#include <algorithm>

namespace quesail {
namespace {

constexpr int kMaxResourceSummaryChars = 128 * 1024;
constexpr int kMaxKubeconfigContexts = 1024;
constexpr int kMaxKubeResources = 5000;
constexpr int kMaxLdifEntries = 5000;

QString sanitizeCliToken(const QString &value) {
    QString out;
    out.reserve(value.size());
    for (QChar ch : value) {
        if (ch == QLatin1Char('\0') || ch == QLatin1Char('\r') || ch == QLatin1Char('\n'))
            continue;
        out.append(ch);
    }
    return out.trimmed();
}

QString stripYamlInlineComment(const QString &line) {
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar ch = line.at(i);
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                inDouble = false;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < line.size() && line.at(i + 1) == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('#')) {
            if (i == 0 || line.at(i - 1).isSpace())
                return line.left(i);
        }
    }
    return line;
}

QString unquoteYamlScalar(const QString &raw) {
    const QString t = raw.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\''))) {
        QString inner = t.mid(1, t.size() - 2);
        inner.replace(QStringLiteral("''"), QStringLiteral("'"));
        return inner;
    }
    if (t.size() >= 2 && t.startsWith(QLatin1Char('"')) && t.endsWith(QLatin1Char('"'))) {
        QString inner = t.mid(1, t.size() - 2);
        QString out;
        out.reserve(inner.size());
        for (int i = 0; i < inner.size(); ++i) {
            if (inner.at(i) == QLatin1Char('\\') && i + 1 < inner.size()) {
                const QChar next = inner.at(i + 1);
                if (next == QLatin1Char('n'))
                    out.append(QLatin1Char('\n'));
                else if (next == QLatin1Char('t'))
                    out.append(QLatin1Char('\t'));
                else
                    out.append(next);
                ++i;
            } else {
                out.append(inner.at(i));
            }
        }
        return out;
    }
    return t;
}

bool splitYamlKeyValue(const QString &text, QString &keyOut, QString &valueOut) {
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (inDouble) {
            if (escaped)
                escaped = false;
            else if (ch == QLatin1Char('\\'))
                escaped = true;
            else if (ch == QLatin1Char('"'))
                inDouble = false;
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char(':')) {
            if (i + 1 == text.size() || text.at(i + 1).isSpace()) {
                keyOut = unquoteYamlScalar(text.left(i));
                valueOut = unquoteYamlScalar(text.mid(i + 1));
                return !keyOut.isEmpty();
            }
        }
    }
    return false;
}

QString normalizeResourceKindName(const QString &rawKind, const QString &listKind) {
    const QString trimmed = rawKind.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    const QString lower = listKind.trimmed().toLower();
    if (lower == QLatin1String("pods") || lower == QLatin1String("pod") || lower == QLatin1String("po"))
        return QStringLiteral("Pod");
    if (lower == QLatin1String("deployments") || lower == QLatin1String("deployment") || lower == QLatin1String("deploy"))
        return QStringLiteral("Deployment");
    if (lower == QLatin1String("services") || lower == QLatin1String("service") || lower == QLatin1String("svc"))
        return QStringLiteral("Service");
    if (lower == QLatin1String("configmaps") || lower == QLatin1String("configmap") || lower == QLatin1String("cm"))
        return QStringLiteral("ConfigMap");
    if (lower == QLatin1String("secrets") || lower == QLatin1String("secret"))
        return QStringLiteral("Secret");
    if (listKind.endsWith(QStringLiteral("List")) && listKind.size() > 4)
        return listKind.left(listKind.size() - 4);
    return trimmed;
}

QJsonObject maskSecretJsonObject(const QJsonObject &obj) {
    QJsonObject sanitized = obj;
    const QString masked = QStringLiteral("[已掩码]");

    auto maskMapField = [&sanitized, &masked](const QString &fieldName) {
        if (!sanitized.contains(fieldName) || !sanitized.value(fieldName).isObject())
            return;
        const QJsonObject origMap = sanitized.value(fieldName).toObject();
        QJsonObject maskedMap;
        for (auto it = origMap.constBegin(); it != origMap.constEnd(); ++it)
            maskedMap.insert(it.key(), masked);
        sanitized.insert(fieldName, maskedMap);
    };

    maskMapField(QStringLiteral("data"));
    maskMapField(QStringLiteral("stringData"));

    if (sanitized.contains(QStringLiteral("metadata")) && sanitized.value(QStringLiteral("metadata")).isObject()) {
        QJsonObject meta = sanitized.value(QStringLiteral("metadata")).toObject();
        if (meta.contains(QStringLiteral("annotations")) && meta.value(QStringLiteral("annotations")).isObject()) {
            QJsonObject annotations = meta.value(QStringLiteral("annotations")).toObject();
            const QString lastAppliedKey = QStringLiteral("kubectl.kubernetes.io/last-applied-configuration");
            if (annotations.contains(lastAppliedKey))
                annotations.insert(lastAppliedKey, masked);
            meta.insert(QStringLiteral("annotations"), annotations);
            sanitized.insert(QStringLiteral("metadata"), meta);
        }
    }
    return sanitized;
}

QString boundedPrettyJson(const QJsonObject &obj) {
    QString text = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    if (text.size() > kMaxResourceSummaryChars) {
        text = quesail::trText(QStringLiteral("%1\n... (输出已截断，超过 128 KiB)")).arg(text.left(kMaxResourceSummaryChars));
    }
    return text;
}

bool isSecretLdapAttribute(const QString &attrName) {
    const int semi = attrName.indexOf(QLatin1Char(';'));
    const QString base = (semi >= 0 ? attrName.left(semi) : attrName).trimmed().toLower();
    return base == QLatin1String("userpassword") ||
           base == QLatin1String("unicodepwd") ||
           base == QLatin1String("sambantpassword") ||
           base == QLatin1String("sambalmpassword") ||
           base == QLatin1String("krbprincipalkey") ||
           base == QLatin1String("authpassword");
}

QString decodeLdifBase64Value(const QByteArray &rawBase64) {
    const QByteArray decoded = QByteArray::fromBase64(rawBase64.trimmed());
    if (decoded.isEmpty() && !rawBase64.trimmed().isEmpty())
        return QStringLiteral("[无效 Base64]");
    bool hasBinaryControl = false;
    for (unsigned char c : decoded) {
        if (c == 0 || (c < 0x20 && c != '\n' && c != '\r' && c != '\t')) {
            hasBinaryControl = true;
            break;
        }
    }
    if (hasBinaryControl)
        return quesail::trText(QStringLiteral("[二进制 %1 字节]")).arg(decoded.size());
    const QString utf8 = QString::fromUtf8(decoded);
    if (utf8.contains(QChar::ReplacementCharacter))
        return quesail::trText(QStringLiteral("[二进制 %1 字节]")).arg(decoded.size());
    return utf8;
}

void appendEntryAttribute(LdapEntry &entry, const QString &attrName, const QString &value) {
    for (auto &pair : entry.attributes) {
        if (pair.first.compare(attrName, Qt::CaseInsensitive) == 0) {
            pair.second.append(value);
            return;
        }
    }
    entry.attributes.append({attrName, {value}});
}

bool containsControlOrWhitespace(const QString &text) {
    for (QChar ch : text) {
        if (ch.isSpace() || ch.unicode() < 0x20)
            return true;
    }
    return false;
}

} // namespace

QVector<KubeContextInfo> parseKubeconfigYaml(const QString &yamlText, QString *currentContextOut) {
    QVector<KubeContextInfo> contexts;
    QString currentContext;

    QString normalized = yamlText;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'));

    bool inContexts = false;
    int itemIndent = -1;
    bool hasActiveItem = false;
    KubeContextInfo activeItem;
    bool inNestedContext = false;
    int nestedChildIndent = -1;

    auto flushActiveItem = [&]() {
        if (!hasActiveItem)
            return;
        if (!activeItem.name.isEmpty() || !activeItem.cluster.isEmpty() || !activeItem.user.isEmpty()) {
            if (contexts.size() < kMaxKubeconfigContexts)
                contexts.append(activeItem);
        }
        activeItem = {};
        hasActiveItem = false;
        inNestedContext = false;
        nestedChildIndent = -1;
    };

    for (const QString &rawLine : lines) {
        const QString cleaned = stripYamlInlineComment(rawLine);
        if (cleaned.trimmed().isEmpty())
            continue;

        int indent = 0;
        while (indent < cleaned.size() && cleaned.at(indent) == QLatin1Char(' '))
            ++indent;
        const QString content = cleaned.mid(indent).trimmed();
        if (content.isEmpty())
            continue;

        const bool isSequenceDash = (content == QLatin1String("-") || content.startsWith(QStringLiteral("- ")));

        if (indent == 0 && !isSequenceDash) {
            flushActiveItem();
            inContexts = false;
            itemIndent = -1;

            QString key;
            QString value;
            if (splitYamlKeyValue(content, key, value)) {
                if (key == QLatin1String("current-context")) {
                    currentContext = value;
                } else if (key == QLatin1String("contexts")) {
                    if (value != QLatin1String("[]"))
                        inContexts = true;
                }
            }
            continue;
        }

        if (!inContexts)
            continue;

        if (isSequenceDash && (itemIndent < 0 || indent <= itemIndent)) {
            flushActiveItem();
            hasActiveItem = true;
            itemIndent = indent;
            inNestedContext = false;
            nestedChildIndent = -1;

            const QString afterDash = content.mid(1).trimmed();
            if (!afterDash.isEmpty()) {
                QString key;
                QString value;
                if (splitYamlKeyValue(afterDash, key, value)) {
                    if (key == QLatin1String("name")) {
                        activeItem.name = value;
                    } else if (key == QLatin1String("context")) {
                        inNestedContext = true;
                        nestedChildIndent = -1;
                    }
                }
            }
            continue;
        }

        if (!hasActiveItem || indent <= itemIndent)
            continue;

        if (inNestedContext && nestedChildIndent >= 0 && indent < nestedChildIndent) {
            inNestedContext = false;
            nestedChildIndent = -1;
        }

        QString key;
        QString value;
        if (!splitYamlKeyValue(content, key, value))
            continue;

        if (!inNestedContext) {
            if (key == QLatin1String("name")) {
                activeItem.name = value;
            } else if (key == QLatin1String("context")) {
                inNestedContext = true;
                nestedChildIndent = -1;
            }
        } else {
            if (nestedChildIndent < 0)
                nestedChildIndent = indent;
            if (key == QLatin1String("cluster"))
                activeItem.cluster = value;
            else if (key == QLatin1String("user"))
                activeItem.user = value;
            else if (key == QLatin1String("namespace"))
                activeItem.defaultNamespace = value;
        }
    }

    flushActiveItem();

    for (auto &ctx : contexts)
        ctx.isCurrent = (!currentContext.isEmpty() && ctx.name == currentContext);

    if (currentContextOut)
        *currentContextOut = currentContext;
    return contexts;
}

QVector<KubeResourceItem> parseKubectlResourceListJson(const QByteArray &jsonBytes, const QString &fallbackKind) {
    QVector<KubeResourceItem> items;
    if (jsonBytes.trimmed().isEmpty())
        return items;

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return items;

    const QJsonObject root = doc.object();
    const QString rootKind = root.value(QStringLiteral("kind")).toString();

    QJsonArray rawArray;
    if (root.contains(QStringLiteral("items")) && root.value(QStringLiteral("items")).isArray()) {
        rawArray = root.value(QStringLiteral("items")).toArray();
    } else if (root.contains(QStringLiteral("metadata")) && root.value(QStringLiteral("metadata")).isObject()) {
        rawArray.append(root);
    } else {
        return items;
    }

    const int count = qMin(rawArray.size(), kMaxKubeResources);
    items.reserve(count);

    for (int i = 0; i < count; ++i) {
        if (!rawArray.at(i).isObject())
            continue;
        const QJsonObject obj = rawArray.at(i).toObject();
        const QJsonObject metadata = obj.value(QStringLiteral("metadata")).toObject();
        const QJsonObject spec = obj.value(QStringLiteral("spec")).toObject();
        const QJsonObject statusObj = obj.value(QStringLiteral("status")).toObject();

        KubeResourceItem item;
        item.kind = normalizeResourceKindName(obj.value(QStringLiteral("kind")).toString(),
                                              fallbackKind.isEmpty() ? rootKind : fallbackKind);
        if (item.kind.isEmpty())
            item.kind = QStringLiteral("Resource");
        item.name = metadata.value(QStringLiteral("name")).toString();
        item.ns = metadata.value(QStringLiteral("namespace")).toString();
        item.ageOrCreated = metadata.value(QStringLiteral("creationTimestamp")).toString();

        const QString lowerKind = item.kind.toLower();
        if (lowerKind == QLatin1String("pod")) {
            QString phase = statusObj.value(QStringLiteral("phase")).toString();
            if (!metadata.value(QStringLiteral("deletionTimestamp")).toString().isEmpty())
                phase = QStringLiteral("Terminating");
            item.status = phase.isEmpty() ? QStringLiteral("Unknown") : phase;

            const QJsonArray containerStatuses = statusObj.value(QStringLiteral("containerStatuses")).toArray();
            int readyCount = 0;
            int totalCount = containerStatuses.size();
            for (const QJsonValue &csVal : containerStatuses) {
                if (csVal.toObject().value(QStringLiteral("ready")).toBool())
                    ++readyCount;
            }
            QStringList detailParts;
            if (totalCount > 0)
                detailParts << QStringLiteral("Ready %1/%2").arg(readyCount).arg(totalCount);
            const QString nodeName = spec.value(QStringLiteral("nodeName")).toString();
            if (!nodeName.isEmpty())
                detailParts << QStringLiteral("Node: %1").arg(nodeName);
            const QString podIp = statusObj.value(QStringLiteral("podIP")).toString();
            if (!podIp.isEmpty())
                detailParts << QStringLiteral("IP: %1").arg(podIp);
            item.detail = detailParts.join(QStringLiteral(" · "));
            item.yamlOrJsonSummary = boundedPrettyJson(obj);
        } else if (lowerKind == QLatin1String("deployment")) {
            const int desired = spec.value(QStringLiteral("replicas")).toVariant().toInt();
            const int ready = statusObj.value(QStringLiteral("readyReplicas")).toVariant().toInt();
            const int available = statusObj.value(QStringLiteral("availableReplicas")).toVariant().toInt();
            const int updated = statusObj.value(QStringLiteral("updatedReplicas")).toVariant().toInt();
            item.status = quesail::trText(QStringLiteral("%1/%2 就绪")).arg(ready).arg(desired);
            item.detail = QStringLiteral("Updated: %1 · Available: %2").arg(updated).arg(available);
            item.yamlOrJsonSummary = boundedPrettyJson(obj);
        } else if (lowerKind == QLatin1String("service")) {
            const QString svcType = spec.value(QStringLiteral("type")).toString();
            const QString clusterIp = spec.value(QStringLiteral("clusterIP")).toString();
            item.status = svcType.isEmpty() ? QStringLiteral("ClusterIP") : svcType;
            QStringList portDescs;
            const QJsonArray ports = spec.value(QStringLiteral("ports")).toArray();
            for (const QJsonValue &pVal : ports) {
                const QJsonObject pObj = pVal.toObject();
                const int port = pObj.value(QStringLiteral("port")).toVariant().toInt();
                const int nodePort = pObj.value(QStringLiteral("nodePort")).toVariant().toInt();
                const QString proto = pObj.value(QStringLiteral("protocol")).toString(QStringLiteral("TCP"));
                if (nodePort > 0)
                    portDescs << QStringLiteral("%1:%2/%3").arg(port).arg(nodePort).arg(proto);
                else
                    portDescs << QStringLiteral("%1/%2").arg(port).arg(proto);
            }
            QStringList detailParts;
            if (!clusterIp.isEmpty())
                detailParts << QStringLiteral("ClusterIP: %1").arg(clusterIp);
            if (!portDescs.isEmpty())
                detailParts << portDescs.join(QStringLiteral(", "));
            item.detail = detailParts.join(QStringLiteral(" · "));
            item.yamlOrJsonSummary = boundedPrettyJson(obj);
        } else if (lowerKind == QLatin1String("configmap")) {
            const QJsonObject dataObj = obj.value(QStringLiteral("data")).toObject();
            const QJsonObject binObj = obj.value(QStringLiteral("binaryData")).toObject();
            const int totalKeys = dataObj.size() + binObj.size();
            item.status = quesail::trText(QStringLiteral("%1 项")).arg(totalKeys);
            QStringList keys = dataObj.keys() + binObj.keys();
            std::sort(keys.begin(), keys.end());
            if (keys.size() > 8)
                keys = keys.mid(0, 8) + QStringList{QStringLiteral("…")};
            item.detail = keys.isEmpty() ? QStringLiteral("空 ConfigMap") : QStringLiteral("Keys: %1").arg(keys.join(QStringLiteral(", ")));
            item.yamlOrJsonSummary = boundedPrettyJson(obj);
        } else if (lowerKind == QLatin1String("secret")) {
            const QString secretType = obj.value(QStringLiteral("type")).toString(QStringLiteral("Opaque"));
            const QJsonObject dataObj = obj.value(QStringLiteral("data")).toObject();
            const QJsonObject strObj = obj.value(QStringLiteral("stringData")).toObject();
            QStringList keys = dataObj.keys() + strObj.keys();
            std::sort(keys.begin(), keys.end());
            keys.removeDuplicates();
            item.status = quesail::trText(QStringLiteral("%1 (%2 项)")).arg(secretType).arg(keys.size());
            if (keys.size() > 8)
                keys = keys.mid(0, 8) + QStringList{QStringLiteral("…")};
            item.detail = keys.isEmpty()
                              ? QStringLiteral("空 Secret（值已掩码）")
                              : quesail::trText(QStringLiteral("Keys (值已掩码): %1")).arg(keys.join(QStringLiteral(", ")));
            item.yamlOrJsonSummary = boundedPrettyJson(maskSecretJsonObject(obj));
        } else {
            const QString phase = statusObj.value(QStringLiteral("phase")).toString();
            item.status = phase.isEmpty() ? QStringLiteral("Active") : phase;
            item.yamlOrJsonSummary = boundedPrettyJson(obj);
        }

        items.append(item);
    }

    return items;
}

QStringList buildKubectlArgs(const QString &context, const QString &ns, const QString &resourceKind,
                             const QString &name) {
    const QString ctx = sanitizeCliToken(context);
    const QString nsClean = sanitizeCliToken(ns);
    const QString kindClean = sanitizeCliToken(resourceKind);
    const QString nameClean = sanitizeCliToken(name);

    QString effectiveKind = kindClean.isEmpty() ? QStringLiteral("pods") : kindClean;
    if (effectiveKind.startsWith(QLatin1Char('-')) || containsControlOrWhitespace(effectiveKind))
        effectiveKind = QStringLiteral("pods");

    QStringList args;
    if (!ctx.isEmpty())
        args << QStringLiteral("--context") << ctx;
    if (!nsClean.isEmpty())
        args << QStringLiteral("--namespace") << nsClean;

    args << QStringLiteral("get") << effectiveKind;
    if (!nameClean.isEmpty() && !nameClean.startsWith(QLatin1Char('-')) && !containsControlOrWhitespace(nameClean))
        args << nameClean;
    args << QStringLiteral("-o") << QStringLiteral("json");
    return args;
}

QStringList buildKubectlLogsArgs(const QString &context, const QString &ns, const QString &podName, int tailLines) {
    KubeLogsOptions opt;
    opt.context = context;
    opt.ns = ns;
    opt.podName = podName;
    opt.tailLines = tailLines;
    return buildKubectlLogsArgs(opt);
}

QStringList buildKubectlLogsArgs(const KubeLogsOptions &options) {
    const QString ctx = sanitizeCliToken(options.context);
    const QString nsClean = sanitizeCliToken(options.ns);
    const QString podClean = sanitizeCliToken(options.podName);
    const QString containerClean = sanitizeCliToken(options.container);
    if (podClean.isEmpty() || containsControlOrWhitespace(podClean))
        return {};

    const int clampedTail = qBound(1, options.tailLines, 5000);
    QStringList args;
    if (!ctx.isEmpty())
        args << QStringLiteral("--context") << ctx;
    if (!nsClean.isEmpty())
        args << QStringLiteral("--namespace") << nsClean;
    args << QStringLiteral("logs");
    if (options.follow)
        args << QStringLiteral("-f");
    if (options.timestamps)
        args << QStringLiteral("--timestamps");
    args << QStringLiteral("--tail") << QString::number(clampedTail);
    if (!containerClean.isEmpty() && !containerClean.startsWith(QLatin1Char('-')) &&
        !containsControlOrWhitespace(containerClean)) {
        args << QStringLiteral("-c") << containerClean;
    }
    if (podClean.startsWith(QLatin1Char('-')))
        args << QStringLiteral("--");
    args << podClean;
    return args;
}

static QStringList kubectlPrefixArgs(const QString &context, const QString &ns) {
    QStringList args;
    const QString ctx = sanitizeCliToken(context);
    const QString nsClean = sanitizeCliToken(ns);
    if (!ctx.isEmpty())
        args << QStringLiteral("--context") << ctx;
    if (!nsClean.isEmpty())
        args << QStringLiteral("--namespace") << nsClean;
    return args;
}

static bool isSafeK8sObjectToken(const QString &tok) {
    return !tok.isEmpty() && !tok.startsWith(QLatin1Char('-')) && !containsControlOrWhitespace(tok);
}

QStringList buildKubectlGetYamlArgs(const QString &context, const QString &ns,
                                    const QString &resourceKind, const QString &name) {
    const QString kindClean = sanitizeCliToken(resourceKind);
    const QString nameClean = sanitizeCliToken(name);
    if (!isSafeK8sObjectToken(kindClean) || !isSafeK8sObjectToken(nameClean))
        return {};
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("get") << kindClean << nameClean << QStringLiteral("-o") << QStringLiteral("yaml");
    return args;
}

QStringList buildKubectlApplyArgs(const QString &context, const QString &ns) {
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("apply") << QStringLiteral("-f") << QStringLiteral("-");
    return args;
}

QStringList buildKubectlScaleArgs(const QString &context, const QString &ns,
                                  const QString &resourceKind, const QString &name, int replicas) {
    const QString kindClean = sanitizeCliToken(resourceKind);
    const QString nameClean = sanitizeCliToken(name);
    if (!isSafeK8sObjectToken(kindClean) || !isSafeK8sObjectToken(nameClean))
        return {};
    const int clamped = qBound(0, replicas, 1000);
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("scale") << QStringLiteral("%1/%2").arg(kindClean, nameClean)
         << QStringLiteral("--replicas=%1").arg(clamped);
    return args;
}

QStringList buildKubectlRolloutRestartArgs(const QString &context, const QString &ns,
                                           const QString &resourceKind, const QString &name) {
    const QString kindClean = sanitizeCliToken(resourceKind);
    const QString nameClean = sanitizeCliToken(name);
    if (!isSafeK8sObjectToken(kindClean) || !isSafeK8sObjectToken(nameClean))
        return {};
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("rollout") << QStringLiteral("restart")
         << QStringLiteral("%1/%2").arg(kindClean, nameClean);
    return args;
}

QStringList buildKubectlDeleteArgs(const QString &context, const QString &ns,
                                   const QString &resourceKind, const QString &name) {
    const QString kindClean = sanitizeCliToken(resourceKind);
    const QString nameClean = sanitizeCliToken(name);
    if (!isSafeK8sObjectToken(kindClean) || !isSafeK8sObjectToken(nameClean))
        return {};
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("delete") << kindClean << nameClean;
    return args;
}

QStringList buildKubectlEventsArgs(const QString &context, const QString &ns,
                                   const QString &fieldSelector) {
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("get") << QStringLiteral("events")
         << QStringLiteral("-o") << QStringLiteral("json");
    const QString fs = sanitizeCliToken(fieldSelector);
    if (!fs.isEmpty() && !fs.startsWith(QLatin1Char('-')))
        args << QStringLiteral("--field-selector") << fs;
    return args;
}

QStringList buildKubectlExecArgs(const QString &context, const QString &ns,
                                 const QString &podName, const QString &container,
                                 const QString &command) {
    const QString podClean = sanitizeCliToken(podName);
    const QString containerClean = sanitizeCliToken(container);
    const QString cmdClean = command.trimmed();
    if (!isSafeK8sObjectToken(podClean) || cmdClean.isEmpty())
        return {};
    QStringList args = kubectlPrefixArgs(context, ns);
    args << QStringLiteral("exec");
    if (isSafeK8sObjectToken(containerClean))
        args << QStringLiteral("-c") << containerClean;
    args << podClean << QStringLiteral("--")
         << QStringLiteral("sh") << QStringLiteral("-c") << cmdClean;
    return args;
}

QVector<K8sEventEntry> parseK8sEventsJson(const QByteArray &jsonBytes) {
    QVector<K8sEventEntry> entries;
    if (jsonBytes.trimmed().isEmpty())
        return entries;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return entries;

    const QJsonObject root = doc.object();
    QJsonArray items;
    if (root.value(QStringLiteral("items")).isArray()) {
        items = root.value(QStringLiteral("items")).toArray();
    } else if (root.contains(QStringLiteral("reason")) || root.contains(QStringLiteral("message"))) {
        items.append(root);
    }

    const int limit = qMin(items.size(), kMaxKubeResources);
    entries.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!items.at(i).isObject())
            continue;
        const QJsonObject obj = items.at(i).toObject();
        const QJsonObject meta = obj.value(QStringLiteral("metadata")).toObject();
        QJsonObject ref = obj.value(QStringLiteral("involvedObject")).toObject();
        if (ref.isEmpty())
            ref = obj.value(QStringLiteral("regarding")).toObject();

        K8sEventEntry e;
        e.type = obj.value(QStringLiteral("type")).toString(QStringLiteral("Normal"));
        e.reason = obj.value(QStringLiteral("reason")).toString();
        e.objectKind = ref.value(QStringLiteral("kind")).toString();
        e.objectName = ref.value(QStringLiteral("name")).toString();
        if (!e.objectKind.isEmpty() && !e.objectName.isEmpty())
            e.involvedObject = QStringLiteral("%1/%2").arg(e.objectKind, e.objectName);
        else
            e.involvedObject = e.objectName.isEmpty() ? e.objectKind : e.objectName;

        int count = obj.value(QStringLiteral("count")).toVariant().toInt();
        if (count <= 0) {
            const QJsonObject series = obj.value(QStringLiteral("series")).toObject();
            count = series.value(QStringLiteral("count")).toVariant().toInt();
        }
        e.count = qMax(1, count);

        e.lastTimestamp = obj.value(QStringLiteral("lastTimestamp")).toString();
        if (e.lastTimestamp.isEmpty())
            e.lastTimestamp = obj.value(QStringLiteral("deprecatedLastTimestamp")).toString();
        if (e.lastTimestamp.isEmpty())
            e.lastTimestamp = obj.value(QStringLiteral("eventTime")).toString();
        if (e.lastTimestamp.isEmpty())
            e.lastTimestamp = meta.value(QStringLiteral("creationTimestamp")).toString();

        e.message = obj.value(QStringLiteral("message")).toString();
        if (e.message.isEmpty())
            e.message = obj.value(QStringLiteral("note")).toString();
        e.ns = meta.value(QStringLiteral("namespace")).toString();
        entries.append(e);
    }
    return entries;
}

bool parseLdapUrl(const QString &url, QString &schemeOut, QString &hostOut, int &portOut, QString &errorOut) {
    schemeOut.clear();
    hostOut.clear();
    portOut = 0;
    errorOut.clear();

    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty()) {
        errorOut = QStringLiteral("LDAP URL 不能为空");
        return false;
    }
    if (containsControlOrWhitespace(trimmed)) {
        errorOut = QStringLiteral("LDAP URL 不能包含空白或控制字符");
        return false;
    }

    const QUrl parsed(trimmed, QUrl::StrictMode);
    if (!parsed.isValid()) {
        errorOut = QStringLiteral("LDAP URL 格式无效");
        return false;
    }

    const QString scheme = parsed.scheme().toLower();
    if (scheme != QLatin1String("ldap") && scheme != QLatin1String("ldaps")) {
        errorOut = QStringLiteral("仅支持 ldap:// 或 ldaps:// 协议");
        return false;
    }

    if (!parsed.userInfo().isEmpty()) {
        errorOut = QStringLiteral("LDAP URL 不允许内嵌用户名或密码");
        return false;
    }

    const QString host = parsed.host().trimmed();
    if (host.isEmpty()) {
        errorOut = QStringLiteral("LDAP URL 缺少主机名");
        return false;
    }

    const int explicitPort = parsed.port(-1);
    const int port = (explicitPort > 0) ? explicitPort : (scheme == QLatin1String("ldaps") ? 636 : 389);
    if (port < 1 || port > 65535) {
        errorOut = QStringLiteral("LDAP 端口号必须在 1 到 65535 之间");
        return false;
    }

    schemeOut = scheme;
    hostOut = host;
    portOut = port;
    return true;
}

bool validateLdapFilter(const QString &filter, QString *error) {
    auto fail = [error](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };

    const QString trimmed = filter.trimmed();
    if (trimmed.isEmpty())
        return fail(QStringLiteral("LDAP 过滤表达式不能为空"));

    for (QChar ch : trimmed) {
        if (ch == QLatin1Char('\0') || ch == QLatin1Char('\r') || ch == QLatin1Char('\n'))
            return fail(QStringLiteral("LDAP 过滤表达式包含非法控制字符"));
    }

    if (!trimmed.startsWith(QLatin1Char('(')) || !trimmed.endsWith(QLatin1Char(')')))
        return fail(QStringLiteral("LDAP 过滤表达式必须以 '(' 开头并以 ')' 结尾"));

    int depth = 0;
    QVector<int> groupContentStart;
    bool hasAssertionOperator = false;

    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        if (ch == QLatin1Char('\\')) {
            if (i + 2 >= trimmed.size())
                return fail(QStringLiteral("LDAP 过滤表达式转义序列不完整"));
            const QChar h1 = trimmed.at(i + 1);
            const QChar h2 = trimmed.at(i + 2);
            auto isHex = [](QChar c) {
                return (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                       (c >= QLatin1Char('a') && c <= QLatin1Char('f')) ||
                       (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
            };
            if (isHex(h1) && isHex(h2))
                i += 2;
            else
                ++i;
            continue;
        }
        if (ch == QLatin1Char('(')) {
            ++depth;
            groupContentStart.append(i + 1);
        } else if (ch == QLatin1Char(')')) {
            if (depth <= 0 || groupContentStart.isEmpty())
                return fail(QStringLiteral("LDAP 过滤表达式括号不匹配"));
            const int startIdx = groupContentStart.takeLast();
            if (i <= startIdx)
                return fail(QStringLiteral("LDAP 过滤表达式存在空括号 '()'"));
            --depth;
            if (depth == 0 && i != trimmed.size() - 1)
                return fail(QStringLiteral("顶层过滤条件只能有一个根括号组"));
        } else if (ch == QLatin1Char('=')) {
            hasAssertionOperator = true;
        }
    }

    if (depth != 0)
        return fail(QStringLiteral("LDAP 过滤表达式括号未闭合"));

    if (!hasAssertionOperator)
        return fail(QStringLiteral("LDAP 过滤表达式缺少属性比较操作符 '='"));

    if (error)
        error->clear();
    return true;
}

QStringList buildLdapSearchArgs(const LdapConnectionSpec &spec, const QString &filter, int sizeLimit) {
    const QString url = sanitizeCliToken(spec.url);
    const QString baseDn = sanitizeCliToken(spec.baseDn);
    const QString bindDn = sanitizeCliToken(spec.bindDn);
    const QString filterClean = sanitizeCliToken(filter);
    const QString effectiveFilter = filterClean.isEmpty() ? QStringLiteral("(objectClass=*)") : filterClean;
    const int clampedSize = qBound(1, sizeLimit, 5000);

    // Never pass passwords (-w / -y) on CLI arguments; only non-secret connection flags.
    QStringList args;
    args << QStringLiteral("-x")
         << QStringLiteral("-o") << QStringLiteral("ldif-wrap=no");
    if (spec.startTls)
        args << QStringLiteral("-ZZ");
    if (!url.isEmpty())
        args << QStringLiteral("-H") << url;
    if (!baseDn.isEmpty())
        args << QStringLiteral("-b") << baseDn;
    if (!bindDn.isEmpty())
        args << QStringLiteral("-D") << bindDn;
    args << QStringLiteral("-z") << QString::number(clampedSize)
         << effectiveFilter;
    return args;
}

QVector<LdapEntry> parseLdifEntries(const QString &ldifText, bool maskSecrets) {
    QVector<LdapEntry> entries;
    if (ldifText.trimmed().isEmpty())
        return entries;

    QString normalized = ldifText;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    // Step 1: Unfold RFC 2849 continuation lines (lines beginning with a single space).
    const QStringList rawLines = normalized.split(QLatin1Char('\n'));
    QStringList unfoldedLines;
    unfoldedLines.reserve(rawLines.size());
    for (const QString &line : rawLines) {
        if (!line.isEmpty() && line.at(0) == QLatin1Char(' ') && !unfoldedLines.isEmpty()) {
            unfoldedLines.last().append(line.mid(1));
        } else {
            unfoldedLines.append(line);
        }
    }

    // Step 2: Parse entry blocks separated by blank lines.
    LdapEntry current;
    bool hasDn = false;

    auto flushEntry = [&]() {
        if (hasDn && !current.dn.isEmpty() && entries.size() < kMaxLdifEntries)
            entries.append(current);
        current = {};
        hasDn = false;
    };

    for (const QString &line : unfoldedLines) {
        if (line.trimmed().isEmpty()) {
            flushEntry();
            continue;
        }
        if (line.startsWith(QLatin1Char('#')))
            continue;

        const int colonIdx = line.indexOf(QLatin1Char(':'));
        if (colonIdx <= 0)
            continue;

        const QString attrName = line.left(colonIdx).trimmed();
        if (attrName.isEmpty())
            continue;

        bool isBase64 = false;
        int valStart = colonIdx + 1;
        if (valStart < line.size() && line.at(valStart) == QLatin1Char(':')) {
            isBase64 = true;
            ++valStart;
        } else if (valStart < line.size() && line.at(valStart) == QLatin1Char('<')) {
            // URL attribute indicator (`attr:< file://...`): never dereference external URLs.
            ++valStart;
        }

        while (valStart < line.size() && line.at(valStart) == QLatin1Char(' '))
            ++valStart;
        const QString rawValue = line.mid(valStart);

        if (attrName.compare(QStringLiteral("dn"), Qt::CaseInsensitive) == 0) {
            if (hasDn)
                flushEntry();
            current.dn = isBase64 ? decodeLdifBase64Value(rawValue.toUtf8()) : rawValue;
            hasDn = !current.dn.isEmpty();
            continue;
        }

        if (!hasDn)
            continue;

        QString finalValue;
        if (maskSecrets && isSecretLdapAttribute(attrName)) {
            finalValue = QStringLiteral("[已掩码]");
        } else if (isBase64) {
            finalValue = decodeLdifBase64Value(rawValue.toUtf8());
        } else {
            finalValue = rawValue;
        }

        appendEntryAttribute(current, attrName, finalValue);
    }

    flushEntry();
    return entries;
}

static bool ldifNeedsBase64(const QString &value) {
    if (value.isEmpty())
        return false;
    const QChar first = value.at(0);
    if (first == QLatin1Char(' ') || first == QLatin1Char(':') || first == QLatin1Char('<'))
        return true;
    if (value.at(value.size() - 1) == QLatin1Char(' '))
        return true;
    for (int i = 0; i < value.size(); ++i) {
        const ushort u = value.at(i).unicode();
        if (u < 0x20 || u > 0x7E)
            return true;
    }
    return false;
}

static QString formatLdifAttrLine(const QString &name, const QString &value) {
    if (ldifNeedsBase64(value))
        return QStringLiteral("%1:: %2").arg(name, QString::fromLatin1(value.toUtf8().toBase64()));
    return QStringLiteral("%1: %2").arg(name, value);
}

QString buildLdifAdd(const LdapEntry &entry) {
    const QString dnClean = sanitizeCliToken(entry.dn);
    if (dnClean.isEmpty())
        return {};
    QStringList lines;
    lines << formatLdifAttrLine(QStringLiteral("dn"), dnClean);
    lines << QStringLiteral("changetype: add");
    for (int i = 0; i < entry.attributes.size(); ++i) {
        const auto &pair = entry.attributes.at(i);
        const QString attrName = sanitizeCliToken(pair.first);
        if (attrName.isEmpty() || attrName.compare(QStringLiteral("dn"), Qt::CaseInsensitive) == 0)
            continue;
        for (int j = 0; j < pair.second.size(); ++j)
            lines << formatLdifAttrLine(attrName, pair.second.at(j));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString buildLdifModify(const LdapModifyEntry &entry) {
    const QString dnClean = sanitizeCliToken(entry.dn);
    if (dnClean.isEmpty())
        return {};
    QStringList lines;
    lines << formatLdifAttrLine(QStringLiteral("dn"), dnClean);
    lines << QStringLiteral("changetype: modify");
    bool firstChange = true;
    for (int i = 0; i < entry.changes.size(); ++i) {
        const LdapModifyAttribute &chg = entry.changes.at(i);
        const QString attrName = sanitizeCliToken(chg.name);
        if (attrName.isEmpty())
            continue;
        if (!firstChange)
            lines << QStringLiteral("-");
        firstChange = false;

        QString opStr = QStringLiteral("replace");
        if (chg.op == LdapModifyOp::Add)
            opStr = QStringLiteral("add");
        else if (chg.op == LdapModifyOp::Delete)
            opStr = QStringLiteral("delete");
        lines << QStringLiteral("%1: %2").arg(opStr, attrName);
        for (int j = 0; j < chg.values.size(); ++j)
            lines << formatLdifAttrLine(attrName, chg.values.at(j));
    }
    if (firstChange)
        return {};
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString buildLdifDelete(const QString &dn) {
    const QString dnClean = sanitizeCliToken(dn);
    if (dnClean.isEmpty())
        return {};
    QStringList lines;
    lines << formatLdifAttrLine(QStringLiteral("dn"), dnClean);
    lines << QStringLiteral("changetype: delete");
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString buildLdapModifyPasswordLdif(const QString &dn, const QString &newPassword) {
    LdapModifyEntry entry;
    entry.dn = dn;
    LdapModifyAttribute chg;
    chg.op = LdapModifyOp::Replace;
    chg.name = QStringLiteral("userPassword");
    chg.values = QStringList{newPassword};
    entry.changes.append(chg);
    return buildLdifModify(entry);
}

QStringList buildLdapModifyArgs(const LdapConnectionSpec &spec, bool isAdd) {
    const QString url = sanitizeCliToken(spec.url);
    const QString bindDn = sanitizeCliToken(spec.bindDn);
    // Never pass passwords on CLI arguments; callers provide -y <tempFile> in memory lifecycle.
    QStringList args;
    args << QStringLiteral("-x");
    if (isAdd) {
        // ldapadd implies add; keep args compatible with both ldapadd and ldapmodify -a
        args << QStringLiteral("-a");
    }
    if (spec.startTls)
        args << QStringLiteral("-ZZ");
    if (!url.isEmpty())
        args << QStringLiteral("-H") << url;
    if (!bindDn.isEmpty())
        args << QStringLiteral("-D") << bindDn;
    return args;
}

QStringList buildLdapDeleteArgs(const LdapConnectionSpec &spec, const QString &dn) {
    const QString url = sanitizeCliToken(spec.url);
    const QString bindDn = sanitizeCliToken(spec.bindDn);
    const QString dnClean = sanitizeCliToken(dn);
    if (dnClean.isEmpty())
        return {};
    QStringList args;
    args << QStringLiteral("-x");
    if (spec.startTls)
        args << QStringLiteral("-ZZ");
    if (!url.isEmpty())
        args << QStringLiteral("-H") << url;
    if (!bindDn.isEmpty())
        args << QStringLiteral("-D") << bindDn;
    args << dnClean;
    return args;
}

KubePortForwardCommand buildKubePortForwardCommand(const KubePortForwardSpec &spec) {
    KubePortForwardCommand cmd;
    const QString resourceName = spec.resourceName.trimmed();
    const QString resourceType = spec.resourceType.trimmed().isEmpty()
                                     ? QStringLiteral("svc")
                                     : spec.resourceType.trimmed().toLower();
    const QString listenAddress = spec.listenAddress.trimmed().isEmpty()
                                      ? QStringLiteral("127.0.0.1")
                                      : spec.listenAddress.trimmed();

    auto isSafeToken = [](const QString &tok) {
        if (tok.isEmpty() || tok.contains(QChar::Null))
            return false;
        for (const QChar ch : tok) {
            if (ch.isSpace() || ch == QLatin1Char(';') || ch == QLatin1Char('&') ||
                ch == QLatin1Char('|') || ch == QLatin1Char('$') || ch == QLatin1Char('`') ||
                ch == QLatin1Char('\'') || ch == QLatin1Char('"')) {
                return false;
            }
        }
        return true;
    };

    static const QSet<QString> kAllowedTypes{
        QStringLiteral("svc"), QStringLiteral("service"),
        QStringLiteral("pod"), QStringLiteral("pods"),
        QStringLiteral("deployment"), QStringLiteral("deploy"),
        QStringLiteral("statefulset"), QStringLiteral("sts")
    };
    if (!kAllowedTypes.contains(resourceType)) {
        cmd.error = QStringLiteral("不支持的 Kubernetes 端口转发资源类型。");
        return cmd;
    }
    if (!isSafeToken(resourceName) || !isSafeToken(listenAddress)) {
        cmd.error = QStringLiteral("Kubernetes 资源名称或监听地址包含非法字符。");
        return cmd;
    }
    if (!spec.contextName.trimmed().isEmpty() && !isSafeToken(spec.contextName.trimmed())) {
        cmd.error = QStringLiteral("Kubernetes context 名称无效。");
        return cmd;
    }
    if (!spec.namespaceName.trimmed().isEmpty() && !isSafeToken(spec.namespaceName.trimmed())) {
        cmd.error = QStringLiteral("Kubernetes namespace 名称无效。");
        return cmd;
    }
    if (spec.localPort < 1 || spec.localPort > 65535 ||
        spec.remotePort < 1 || spec.remotePort > 65535) {
        cmd.error = QStringLiteral("端口转发端口号必须在 1 到 65535 之间。");
        return cmd;
    }

    if (!spec.contextName.trimmed().isEmpty())
        cmd.arguments << QStringLiteral("--context") << spec.contextName.trimmed();
    if (!spec.namespaceName.trimmed().isEmpty())
        cmd.arguments << QStringLiteral("-n") << spec.namespaceName.trimmed();
    cmd.arguments << QStringLiteral("port-forward")
                  << QStringLiteral("--address") << listenAddress
                  << QStringLiteral("%1/%2").arg(resourceType, resourceName)
                  << QStringLiteral("%1:%2").arg(spec.localPort).arg(spec.remotePort);

    cmd.valid = true;
    cmd.displayCommand = cmd.program + QLatin1Char(' ') + cmd.arguments.join(QLatin1Char(' '));
    return cmd;
}

} // namespace quesail
