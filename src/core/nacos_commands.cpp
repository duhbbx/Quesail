#include "quesail/nacos_commands.hpp"
#include "quesail/i18n.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QUrl>
#include <algorithm>

namespace quesail {
namespace {
using native::fail;
using Form = QVector<QPair<QByteArray,QString>>;
constexpr auto configPath="/nacos/v3/admin/cs/config";
constexpr auto namespacePath="/nacos/v3/admin/core/namespace";
constexpr auto historyPath="/nacos/v3/admin/cs/history";

QByteArray encode(const Form& fields) {
    QList<QByteArray> pairs;
    for (const auto& field : fields) pairs << field.first+'='+QUrl::toPercentEncoding(field.second);
    return pairs.join('&');
}

QString component(const QJsonValue& value,const QString& label,const QString& fallback = {}) {
    const auto text=value.toString(fallback);
    if (text.isEmpty() || text.size()>255 || text.trimmed()!=text || text.contains(QRegularExpression("[\\x00-\\x1F\\x7F]")))
        fail(quesail::trText(QStringLiteral("Nacos %1 无效。")).arg(label));
    return text;
}

int positive(const QJsonObject& command,const QString& field,int fallback,int max=500) {
    if (!command.contains(field)) return fallback;
    const auto value=command.value(field).toInt(-1);
    if (value<1 || value>max) fail(quesail::trText(QStringLiteral("Nacos %1 超出范围。")).arg(field));
    return value;
}

QString stringId(const QJsonValue& value) {
    if (value.isString()) return value.toString();
    const auto number=value.toDouble(-1);
    if (number<0 || number>=0x1p53 || number!=double(qint64(number))) return {};
    return QString::number(qint64(number));
}

QJsonObject configMetadata(const QJsonObject& record) {
    QJsonObject metadata;
    for (const auto* field : {"appName","configTags","desc","use","effect","schema"})
        if (record.value(field).isString()) metadata[field]=record.value(field);
    return metadata;
}

QString scope(const QJsonObject& entry) {
    auto value=entry.value("namespaceId").toString();
    if (value.isEmpty()) value=entry.value("namespace").toString();
    return value.isEmpty() ? QString("public") : value;
}

bool matchesIdentity(const NacosRequest& request,const QJsonObject& item) {
    const auto entryNamespace=scope(item);
    return (request.namespaceId.isEmpty() || request.namespaceId==entryNamespace) &&
        (request.group.isEmpty() || request.group==item.value("groupName").toString()) &&
        (request.dataId.isEmpty() || request.dataId==item.value("dataId").toString());
}
}

bool isNacosMutation(const QString& operation) {
    return operation=="createConfig" || operation=="updateConfig" || operation=="deleteConfig" ||
        operation=="renameConfig" ||
        operation=="createNamespace" || operation=="updateNamespace" || operation=="deleteNamespace";
}

NacosRequest nacosRequest(const ConnectionProfile& profile,const QJsonObject& command) {
    NacosRequest out;
    out.operation=command.value("operation").toString();
    out.writes=isNacosMutation(out.operation);
    if (profile.driver!=DatabaseKind::Nacos || (out.writes && profile.readOnly)) fail("该连接未启用 Nacos 写入。");
    const auto add=[&](const char* field,Form& values) {
        if (!command.contains(field)) return;
        const auto value=command.value(field);
        if (!value.isString() || value.toString().contains(QChar(0)) || value.toString().toUtf8().size()>1024*1024)
            fail(quesail::trText(QString("Nacos %1 必须为有效文本。")).arg(field));
        values << qMakePair(QByteArray(field),value.toString());
    };
    auto allowed=QStringList{"operation"};
    Form fields;
    out.method="GET";
    if (out.operation=="namespaces") out.path=QByteArray(namespacePath)+"/list";
    else if (out.operation=="info") out.path="/nacos/v3/admin/core/state";
    else {
        if (command.contains("namespaceId") && !command.value("namespaceId").isString())
            fail("Nacos namespaceId 必须为文本。");
        out.namespaceId=component(command.value("namespaceId"),"命名空间",profile.database.isEmpty() ? QString("public") : profile.database);
        fields << qMakePair(QByteArray("namespaceId"),out.namespaceId);
        allowed << "namespaceId";
        if (out.operation=="services") {
            out.path="/nacos/v3/admin/ns/service/list";
            out.page=positive(command,"pageNo",1,100000);
            fields << qMakePair(QByteArray("pageNo"),QString::number(out.page))
                   << qMakePair(QByteArray("pageSize"),QString::number(positive(command,"pageSize",100)))
                   << qMakePair(QByteArray("ignoreEmptyService"),QString("false"));
            allowed << "pageNo" << "pageSize";
        } else if (out.operation.endsWith("Namespace") || out.operation=="namespace") {
            out.path=namespacePath;
            if (out.writes && out.namespaceId=="public") fail("无法修改或删除默认命名空间。");
            if (out.operation=="createNamespace" || out.operation=="updateNamespace") {
                out.method=out.operation=="createNamespace" ? "POST" : "PUT";
                if (command.value("namespaceName").toString().trimmed().isEmpty()) fail("请填写命名空间显示名称。");
                allowed << "namespaceName" << "namespaceDesc";
                add("namespaceName",fields);
                add("namespaceDesc",fields);
            } else if (out.operation=="deleteNamespace") {
                allowed << "confirm";
                if (command.value("confirm").toString()!=out.namespaceId) fail("请输入完整命名空间 ID。");
                out.method="DELETE";
            } else if (out.operation!="namespace") fail("Nacos 命名空间操作无效。");
        } else {
            const bool list=out.operation=="configs";
            const bool history=out.operation=="history";
            out.path=list ? QByteArray(configPath)+"/list" : history ? QByteArray(historyPath)+"/list" :
                out.operation=="historyVersion" ? QByteArray(historyPath) : QByteArray(configPath);
            if (command.contains("groupName") && !command.value("groupName").isString())
                fail("Nacos groupName 必须为文本。");
            if (!list || command.contains("groupName")) {
                out.group=component(command.value("groupName"),"分组",QString("DEFAULT_GROUP"));
                fields << qMakePair(QByteArray("groupName"),out.group);
                allowed << "groupName";
            }
            if (!list) {
                out.dataId=component(command.value("dataId"),"配置 ID");
                fields << qMakePair(QByteArray("dataId"),out.dataId);
                allowed << "dataId";
            }
            if (list || history) {
                out.page=positive(command,"pageNo",1,100000);
                fields << qMakePair(QByteArray("pageNo"),QString::number(out.page))
                       << qMakePair(QByteArray("pageSize"),QString::number(positive(command,"pageSize",100)));
                allowed << "pageNo" << "pageSize";
                if (list) fields << qMakePair(QByteArray("search"),QString(out.group.isEmpty() ? "blur" : "accurate"));
            } else if (out.operation=="historyVersion") {
                out.historyId=command.value("historyId").toString();
                bool valid=false;
                const auto id=out.historyId.toLongLong(&valid);
                if (!valid || id<1 || QString::number(id)!=out.historyId) fail("历史版本 ID 无效。");
                fields << qMakePair(QByteArray("nid"),out.historyId);
                allowed << "historyId";
            } else if (out.writes) {
                if (out.operation!="createConfig") {
                    const auto md5=command.value("expectedMd5").toString();
                    static const QRegularExpression hash("^[0-9a-fA-F]{32}$");
                    if (!hash.match(md5).hasMatch()) fail("请先读取配置 MD5。");
                    if (out.operation=="updateConfig") out.expectedMd5=md5.toLatin1();
                    if (stringId(command.value("expectedId")).isEmpty() || stringId(command.value("expectedModified")).isEmpty())
                        fail("请先读取配置 ID 与修改时间。");
                    allowed << "expectedMd5" << "expectedId" << "expectedModified";
                }
                if (out.operation=="deleteConfig") {
                    allowed << "confirm";
                    if (command.value("confirm").toString()!=out.dataId) fail("请输入完整配置 ID。");
                    out.method="DELETE";
                } else if (out.operation=="renameConfig") {
                    if (!command.contains("newDataId") || !command.value("newDataId").isString())
                        fail("请填写新的 Nacos 配置 ID。");
                    if (command.contains("newGroup") && !command.value("newGroup").isString())
                        fail("Nacos newGroup 必须为文本。");
                    out.targetDataId = component(command.value("newDataId"), "新配置 ID");
                    out.targetGroup = command.contains("newGroup")
                        ? component(command.value("newGroup"), "新分组")
                        : out.group;
                    if (out.targetGroup == out.group && out.targetDataId == out.dataId)
                        fail("新分组和配置 ID 不能与原配置完全相同。");
                    allowed << "newDataId" << "newGroup";
                    out.method = "POST";
                } else {
                    out.method="POST";
                    if (!command.value("content").isString()) fail("请填写配置内容。");
                    for (const auto* field : {"type","content","appName","configTags","desc","use","effect","schema"}) {
                        allowed << field;
                        add(field,fields);
                    }
                }
            } else if (out.operation!="config") fail("未知的 Nacos 配置操作。");
        }
    }
    for (auto it=command.constBegin();it!=command.constEnd();++it)
        if (!allowed.contains(it.key())) fail(quesail::trText(QStringLiteral("不支持 Nacos 参数 %1。")).arg(it.key()));
    if (out.method=="POST" || out.method=="PUT") out.body=encode(fields);
    else if (!fields.isEmpty()) out.path+='?'+encode(fields);
    return out;
}

QueryResult decodeNacos(const NacosRequest& request,int status,const QByteArray& bytes,QueryLimits limits,
                       const Cancellation& cancel) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled=true; return std::move(out.result); }
    const auto wrapper=QJsonDocument::fromJson(bytes).object();
    const auto code=wrapper.value("code").toInt(-1);
    const auto operation=request.operation;
    const auto data=wrapper.value("data");
    if (status<200 || status>=300 || (code!=0 && !(operation=="info" && wrapper.value("version").isString()))) {
        if (status==403 || status==401 || code==10001) out.result.error="Nacos 拒绝凭据或当前账号缺少权限。";
        else if (code==20004) out.result.error="Nacos 对象不存在。";
        else if (code==20005) out.result.error="Nacos 配置已经变化，请重新读取后提交。";
        else out.result.error=quesail::trText(QString("Nacos 操作失败（HTTP %1，服务代码 %2）。")).arg(status).arg(code);
        out.result.executionUnknown=request.writes && status>=500 && code!=20005;
        return std::move(out.result);
    }
    const auto add=[&](QVector<QVariant> row) {
        for (auto& value : row) {
            if (value.toString().toUtf8().size()<=limits.maxCellBytes) continue;
            value=QString::fromUtf8(value.toString().toUtf8().left(limits.maxCellBytes));
            out.result.cellTruncated=true;
        }
        return out.add(std::move(row));
    };
    if (request.writes) {
        if (data.isBool() && data.toBool()) out.result.affectedRows=1;
        else {
            out.result.error="Nacos 未确认写入。";
            out.result.executionUnknown=!data.isBool();
        }
    } else if (operation=="info") {
        const auto state=data.isObject() ? data.toObject() : wrapper;
        out.result.columns=QStringList{"服务","版本","运行模式","鉴权类型"};
        add({"Nacos",state.value("version").toString(),state.value("startup_mode").toString(),state.value("auth_system_type").toString()});
    } else if (operation=="namespaces" || operation=="namespace") {
        const bool list=operation=="namespaces";
        if (list ? !data.isArray() : !data.isObject()) fail("Nacos 命名空间响应格式无效。");
        out.result.columns=QStringList{"命名空间 ID","显示名称","说明","配置数","配额"};
        const auto entries=list ? data.toArray() : QJsonArray{data};
        for (const auto& value : entries) {
            if (cancel->load()) break;
            const auto item=value.toObject();
            const auto id=scope(item);
            if (item.isEmpty() || (!list && id!=request.namespaceId)) fail("Nacos 返回了其他命名空间。");
            if (!add({id,item.value("namespaceShowName").toString(id),item.value("namespaceDesc").toString(),
                      item.value("configCount").toVariant(),item.value("quota").toVariant()})) break;
        }
    } else if (operation=="configs" || operation=="history" || operation=="services") {
        const auto page=data.toObject();
        const auto entries=page.value("pageItems");
        if (!entries.isArray()) fail("Nacos 分页响应格式无效。");
        out.result.columns=operation=="configs" ?
            QStringList{"配置 ID","组","命名空间 ID","类型","应用","记录 ID"} :
            operation=="services" ? QStringList{"服务","组","实例数","健康实例数"} :
            QStringList{"历史版本 ID","操作","发布类型","修改时间","用户","配置 ID","组","命名空间 ID"};
        if (page.value("pageNumber").toInt(request.page)!=request.page)
            fail("Nacos 返回了其他分页。");
        out.result.nativeNextPage=page.value("pagesAvailable").toInt() > request.page ? request.page+1 : 0;
        for (const auto& entry : entries.toArray()) {
            if (cancel->load()) break;
            const auto item=entry.toObject();
            if (operation=="services") {
                const auto name=item.value("name").toString();
                if (name.isEmpty()) fail("Nacos 返回了无效的服务行。");
                if (!add({name,item.value("groupName").toString(),item.value("ipCount").toVariant(),
                          item.value("healthyInstanceCount").toVariant()})) break;
                continue;
            }
            if (!matchesIdentity(request,item)) continue;
            const auto storedId=stringId(item.value("id"));
            if (operation=="configs") {
                const auto dataId=item.value("dataId").toString(),group=item.value("groupName").toString();
                if (dataId.isEmpty() || group.isEmpty()) continue;
                if (!add({dataId,group,scope(item),item.value("type").toString(),item.value("appName").toString(),storedId})) break;
            } else if (!storedId.isEmpty() && !add({storedId,item.value("opType").toString().trimmed(),
                                     item.value("publishType").toString(),stringId(item.value("modifyTime")),item.value("srcUser").toString(),
                                     request.dataId,request.group,request.namespaceId}))
                break;
        }
        if (!out.result.cellTruncated) {
            if (operation=="configs") out.result.cachedRecordKind=CachedRecordKind::NacosConfig;
            else if (operation=="history") out.result.cachedRecordKind=CachedRecordKind::NacosHistory;
        }
    } else {
        const auto item=data.toObject();
        if (!matchesIdentity(request,item) ||
            (operation=="historyVersion" && stringId(item.value("id"))!=request.historyId))
            fail("Nacos 返回的配置标识与请求不符。");
        out.result.columns=QStringList{"配置 ID","组","命名空间 ID","内容","类型","MD5","记录 ID","修改时间","配置元数据"};
        add({request.dataId,request.group,request.namespaceId,item.value("content").toVariant(),item.value("type").toString(),
             item.value("md5").toString(),stringId(item.value("id")),stringId(item.value("modifyTime")),
             QString::fromUtf8(QJsonDocument(configMetadata(item)).toJson(QJsonDocument::Compact))});
        if (operation=="config" && !out.result.cellTruncated && !out.result.rows.isEmpty()) out.result.cachedRecordKind=CachedRecordKind::NacosConfig;
    }
    out.result.cancelled=cancel->load();
    return std::move(out.result);
}

NacosRenamePlan buildNacosRenamePlan(const QJsonObject &existingConfig,
                                     const QString &newGroup,
                                     const QString &newDataId) {
    const QString nsId = component(existingConfig.value("namespaceId"), "命名空间", QStringLiteral("public"));
    const QString oldGroup = component(existingConfig.value("groupName"), "分组", QStringLiteral("DEFAULT_GROUP"));
    const QString oldDataId = component(existingConfig.value("dataId"), "配置 ID");
    const QString nextGroup = newGroup.trimmed().isEmpty()
        ? oldGroup
        : component(QJsonValue(newGroup), "新分组");
    const QString nextDataId = component(QJsonValue(newDataId), "新配置 ID");
    if (nextGroup == oldGroup && nextDataId == oldDataId)
        fail("新分组和配置 ID 不能与原配置完全相同。");

    const QString md5 = existingConfig.value("expectedMd5").toString(existingConfig.value("md5").toString());
    static const QRegularExpression hash("^[0-9a-fA-F]{32}$");
    if (!hash.match(md5).hasMatch())
        fail("请先读取原配置 MD5。");
    const QString expectedId = stringId(existingConfig.contains("expectedId")
        ? existingConfig.value("expectedId") : existingConfig.value("id"));
    const QString expectedModified = stringId(existingConfig.contains("expectedModified")
        ? existingConfig.value("expectedModified") : existingConfig.value("modifyTime"));
    if (expectedId.isEmpty() || expectedModified.isEmpty())
        fail("请先读取原配置 ID 与修改时间。");

    QJsonObject createCmd{
        {QStringLiteral("operation"), QStringLiteral("createConfig")},
        {QStringLiteral("namespaceId"), nsId},
        {QStringLiteral("groupName"), nextGroup},
        {QStringLiteral("dataId"), nextDataId},
        {QStringLiteral("content"), existingConfig.value("content").toString()}
    };
    for (const auto *field : {"type", "appName", "configTags", "desc", "use", "effect", "schema"}) {
        if (existingConfig.value(field).isString() && !existingConfig.value(field).toString().isEmpty())
            createCmd.insert(QLatin1String(field), existingConfig.value(field));
    }

    QJsonObject deleteCmd{
        {QStringLiteral("operation"), QStringLiteral("deleteConfig")},
        {QStringLiteral("namespaceId"), nsId},
        {QStringLiteral("groupName"), oldGroup},
        {QStringLiteral("dataId"), oldDataId},
        {QStringLiteral("confirm"), oldDataId},
        {QStringLiteral("expectedMd5"), md5},
        {QStringLiteral("expectedId"), expectedId},
        {QStringLiteral("expectedModified"), expectedModified}
    };
    return {std::move(createCmd), std::move(deleteCmd)};
}

QJsonObject nacosNodeCommand(const CatalogNode& node) {
    if (node.kind=="nacosNamespaces") return {{"operation","namespaces"}};
    if (node.kind=="nacosNamespace") return {{"operation","configs"},{"namespaceId",node.database}};
    if (node.kind=="nacosConfig") return {{"operation","config"},{"namespaceId",node.database},
        {"groupName",node.schema},{"dataId",node.object}};
    return {{"operation","info"}};
}

CatalogResult nacosCatalog(Database& service,const ConnectionProfile& profile,
                           const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult catalog;
    const auto run=[&](const QJsonObject& command,QueryLimits limits) {
        return service.execute(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact)),limits,cancel);
    };
    if (parent.kind=="nacosNamespaces") {
        if (!profile.database.isEmpty()) {
            auto child=parent;
            child.kind="nacosNamespace";
            child.database=child.object=child.name=profile.database;
            child.expandable=true;
            catalog.nodes << std::move(child);
            return catalog;
        }
        const auto result=run({{"operation","namespaces"}},{4096,8*1024*1024,65536});
        catalog.error=result.error;
        catalog.cancelled=result.cancelled;
        catalog.truncated=result.truncated || result.cellTruncated;
        if (!catalog.error.isEmpty() || catalog.cancelled) return catalog;
        for (const auto& row : result.rows) {
            auto child=parent;
            child.kind="nacosNamespace";
            child.database=child.object=row.value(0).toString();
            child.name=row.value(1).toString();
            child.detail=child.database;
            child.expandable=true;
            catalog.nodes << std::move(child);
        }
    } else if (parent.kind=="nacosNamespace") {
        QSet<QString> seen;
        int page=1;
        while (page && !cancel->load() && catalog.nodes.size()<2000) {
            const auto result=run({{"operation","configs"},{"namespaceId",parent.database},
                                   {"pageNo",page},{"pageSize",200}},{200,2*1024*1024,16384});
            catalog.error=result.error;
            catalog.cancelled=result.cancelled;
            catalog.truncated=result.truncated || result.cellTruncated;
            if (!catalog.error.isEmpty() || catalog.cancelled) return catalog;
            const auto empty=result.rows.isEmpty();
            for (const auto& row : result.rows) {
                if (catalog.nodes.size()>=2000) { catalog.truncated=true; break; }
                auto child=parent;
                child.kind="nacosConfig";
                child.name=child.object=row.value(0).toString();
                child.schema=row.value(1).toString();
                const auto identity=child.schema+QChar(0)+child.object;
                if (seen.contains(identity)) continue;
                seen.insert(identity);
                child.detail=child.schema;
                child.expandable=false;
                catalog.nodes << std::move(child);
            }
            if (result.nativeNextPage && (page>=10 || empty || catalog.truncated)) {
                catalog.truncated=true;
                break;
            }
            page=result.nativeNextPage;
        }
        sortNacosCatalogNodesPinnedFirst(profile.id, catalog.nodes);
        catalog.cancelled=cancel->load();
    }
    return catalog;
}

QString nacosPinEntryKey(const QString &namespaceId, const QString &group, const QString &dataId) {
    const QString ns = namespaceId.trimmed().isEmpty() ? QStringLiteral("public") : namespaceId.trimmed();
    const QString grp = group.trimmed().isEmpty() ? QStringLiteral("DEFAULT_GROUP") : group.trimmed();
    return QStringLiteral("%1\x1f%2\x1f%3").arg(ns, grp, dataId.trimmed());
}

QStringList loadPinnedNacosConfigs(const QString &profileId) {
    const QString pid = profileId.trimmed();
    if (pid.isEmpty())
        return {};
    QSettings settings;
    return settings.value(QStringLiteral("nacos/pinnedConfigs/") + pid).toStringList();
}

bool isNacosConfigPinned(const QString &profileId, const QString &namespaceId,
                         const QString &group, const QString &dataId) {
    const QString key = nacosPinEntryKey(namespaceId, group, dataId);
    return loadPinnedNacosConfigs(profileId).contains(key);
}

bool togglePinnedNacosConfig(const QString &profileId, const QString &namespaceId,
                             const QString &group, const QString &dataId) {
    const QString pid = profileId.trimmed();
    if (pid.isEmpty() || dataId.trimmed().isEmpty())
        return false;
    const QString key = nacosPinEntryKey(namespaceId, group, dataId);
    QStringList pinned = loadPinnedNacosConfigs(pid);
    bool nowPinned = false;
    if (pinned.contains(key)) {
        pinned.removeAll(key);
        nowPinned = false;
    } else {
        pinned.prepend(key);
        nowPinned = true;
    }
    QSettings settings;
    if (pinned.isEmpty())
        settings.remove(QStringLiteral("nacos/pinnedConfigs/") + pid);
    else
        settings.setValue(QStringLiteral("nacos/pinnedConfigs/") + pid, pinned);
    return nowPinned;
}

void sortNacosCatalogNodesPinnedFirst(const QString &profileId, QVector<CatalogNode> &nodes) {
    const QStringList pinned = loadPinnedNacosConfigs(profileId);
    if (pinned.isEmpty() || nodes.size() <= 1)
        return;
    QSet<QString> pinnedSet(pinned.cbegin(), pinned.cend());
    std::stable_sort(nodes.begin(), nodes.end(), [&](const CatalogNode &a, const CatalogNode &b) {
        const QString &aDataId = a.object.isEmpty() ? a.name : a.object;
        const QString &bDataId = b.object.isEmpty() ? b.name : b.object;
        const bool aPinned = pinnedSet.contains(nacosPinEntryKey(a.database, a.schema, aDataId));
        const bool bPinned = pinnedSet.contains(nacosPinEntryKey(b.database, b.schema, bDataId));
        return aPinned && !bPinned;
    });
}

NacosEndpointNormalization normalizeNacosApiPaths(const QString &contextPath,
                                                  bool preferV1Auth) {
    NacosEndpointNormalization res;
    QString base = contextPath.trimmed();
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    if (!base.isEmpty() && !base.startsWith(QLatin1Char('/')))
        base.prepend(QLatin1Char('/'));

    // Empty root path works cleanly for rNacos & custom reverse proxies; /nacos works for standard Nacos
    res.basePath = base;
    res.isRnacosCompatible = base.isEmpty() || (base == QLatin1String("/nacos"));
    res.configApiPath = base + QStringLiteral("/v1/cs/configs");
    res.authApiPath = base + (preferV1Auth ? QStringLiteral("/v1/auth/login")
                                           : QStringLiteral("/v2/auth/login"));
    return res;
}

QString resolveNacosConfigListApiPath(const QString &contextPath, int nacosMajorVersion) {
    const NacosEndpointNormalization norm = normalizeNacosApiPaths(contextPath, true);
    if (nacosMajorVersion >= 3)
        return norm.basePath + QStringLiteral("/v3/admin/cs/config/list");
    return norm.basePath + QStringLiteral("/v1/cs/configs");
}

bool extractStructuredJsonPayload(const QString &rawText, QJsonValue *outStructured) {
    const QString trimmed = rawText.trimmed();
    if (trimmed.isEmpty())
        return false;
    QJsonParseError err;
    const QJsonDocument direct = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && (direct.isObject() || direct.isArray())) {
        if (outStructured)
            *outStructured = direct.isObject() ? QJsonValue(direct.object()) : QJsonValue(direct.array());
        return true;
    }
    const int objIdx = trimmed.indexOf(QLatin1Char('{'));
    const int arrIdx = trimmed.indexOf(QLatin1Char('['));
    int start = -1;
    if (objIdx >= 0 && arrIdx >= 0)
        start = qMin(objIdx, arrIdx);
    else
        start = qMax(objIdx, arrIdx);
    if (start < 0)
        return false;
    const QChar closeCh = (trimmed.at(start) == QLatin1Char('{')) ? QLatin1Char('}') : QLatin1Char(']');
    const int end = trimmed.lastIndexOf(closeCh);
    if (end <= start)
        return false;
    const QJsonDocument embedded = QJsonDocument::fromJson(trimmed.mid(start, end - start + 1).toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || (!embedded.isObject() && !embedded.isArray()))
        return false;
    if (outStructured)
        *outStructured = embedded.isObject() ? QJsonValue(embedded.object()) : QJsonValue(embedded.array());
    return true;
}

}
