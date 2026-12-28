// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "search_index_mapping_builder.hpp"

#include "quesail/i18n.hpp"

#include <QSet>

namespace quesail::searchui {
namespace {

bool isContainerType(const QString &type) {
    return type == QLatin1String("object") || type == QLatin1String("nested");
}

bool validAliasName(const QString &alias) {
    if (alias.isEmpty() || alias == QLatin1String(".") || alias == QLatin1String("..") ||
        alias.startsWith(QLatin1Char('.')))
        return false;
    for (const QChar ch : alias) {
        if (ch.isSpace() || ch == QLatin1Char(',') || ch == QLatin1Char('/') ||
            ch == QLatin1Char('\\') || ch == QLatin1Char('?') || ch == QLatin1Char('#') ||
            ch == QLatin1Char('*'))
            return false;
    }
    return true;
}

QJsonObject buildLeafDefinition(const SearchMappingFieldRow &row) {
    const QString type = row.type.trimmed().isEmpty() ? QStringLiteral("text") : row.type.trimmed();
    QJsonObject def{{QStringLiteral("type"), type}};
    if (type == QLatin1String("text")) {
        const QString analyzer = row.analyzer.trimmed();
        const QString searchAnalyzer = row.searchAnalyzer.trimmed();
        if (!analyzer.isEmpty())
            def.insert(QStringLiteral("analyzer"), analyzer);
        if (!searchAnalyzer.isEmpty())
            def.insert(QStringLiteral("search_analyzer"), searchAnalyzer);
        if (row.addKeywordSubfield) {
            def.insert(QStringLiteral("fields"), QJsonObject{
                {QStringLiteral("keyword"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("keyword")},
                    {QStringLiteral("ignore_above"), row.ignoreAbove > 0 ? row.ignoreAbove : 256}
                }}
            });
        }
    } else if (type == QLatin1String("keyword")) {
        if (row.ignoreAbove > 0)
            def.insert(QStringLiteral("ignore_above"), row.ignoreAbove);
    } else if (type == QLatin1String("date")) {
        const QString fmt = row.dateFormat.trimmed();
        if (!fmt.isEmpty())
            def.insert(QStringLiteral("format"), fmt);
    } else if (type == QLatin1String("dense_vector")) {
        if (row.vectorDims > 0)
            def.insert(QStringLiteral("dims"), row.vectorDims);
        const QString sim = row.vectorSimilarity.trimmed();
        if (!sim.isEmpty())
            def.insert(QStringLiteral("similarity"), sim);
    }

    if (!row.indexed && !isContainerType(type))
        def.insert(QStringLiteral("index"), false);
    if (!row.docValues && type != QLatin1String("text") && !isContainerType(type))
        def.insert(QStringLiteral("doc_values"), false);
    const QString nullVal = row.nullValue.trimmed();
    if (!nullVal.isEmpty() && type != QLatin1String("text") && !isContainerType(type))
        def.insert(QStringLiteral("null_value"), nullVal);
    return def;
}

bool insertNestedProperty(QJsonObject &target,
                          const QStringList &segments,
                          int index,
                          const QJsonObject &leafDef,
                          const QString &fullPath,
                          QString *errorOut) {
    const QString &seg = segments.at(index);
    const bool isLast = (index == int(segments.size()) - 1);
    const QString leafType = leafDef.value(QStringLiteral("type")).toString();

    if (isLast) {
        if (target.contains(seg)) {
            const QJsonObject existing = target.value(seg).toObject();
            const bool existingIsContainer = existing.contains(QStringLiteral("properties")) ||
                                             isContainerType(existing.value(QStringLiteral("type")).toString());
            if (isContainerType(leafType) && existingIsContainer) {
                QJsonObject merged = existing;
                merged.insert(QStringLiteral("type"), leafType);
                if (!leafDef.value(QStringLiteral("properties")).isUndefined())
                    merged.insert(QStringLiteral("properties"), leafDef.value(QStringLiteral("properties")));
                target.insert(seg, merged);
                return true;
            }
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("存在重复或冲突字段：%1")).arg(fullPath);
            return false;
        }
        target.insert(seg, leafDef);
        return true;
    }

    QJsonObject parentObj;
    if (target.contains(seg)) {
        parentObj = target.value(seg).toObject();
        const QString existingType = parentObj.value(QStringLiteral("type")).toString();
        if (!existingType.isEmpty() && !isContainerType(existingType)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("字段路径冲突：%1 与已有非对象字段 %2 冲突"))
                                .arg(fullPath, seg);
            return false;
        }
    }
    QJsonObject childProps = parentObj.value(QStringLiteral("properties")).toObject();
    if (!insertNestedProperty(childProps, segments, index + 1, leafDef, fullPath, errorOut))
        return false;
    parentObj.insert(QStringLiteral("properties"), childProps);
    target.insert(seg, parentObj);
    return true;
}

} // namespace

const QStringList &searchFieldTypes() {
    static const QStringList list = {
        QStringLiteral("text"), QStringLiteral("keyword"), QStringLiteral("long"),
        QStringLiteral("integer"), QStringLiteral("short"), QStringLiteral("float"),
        QStringLiteral("double"), QStringLiteral("boolean"), QStringLiteral("date"),
        QStringLiteral("object"), QStringLiteral("nested"), QStringLiteral("ip"),
        QStringLiteral("geo_point"), QStringLiteral("dense_vector")
    };
    return list;
}

const QStringList &searchAnalyzers() {
    static const QStringList list = {
        QString(), QStringLiteral("standard"), QStringLiteral("simple"),
        QStringLiteral("whitespace"), QStringLiteral("keyword"),
        QStringLiteral("ik_max_word"), QStringLiteral("ik_smart")
    };
    return list;
}

const QStringList &searchDateFormats() {
    static const QStringList list = {
        QString(),
        QStringLiteral("strict_date_optional_time||epoch_millis"),
        QStringLiteral("yyyy-MM-dd HH:mm:ss||yyyy-MM-dd||epoch_millis"),
        QStringLiteral("yyyy-MM-dd"),
        QStringLiteral("epoch_millis")
    };
    return list;
}

const QStringList &searchVectorSimilarities() {
    static const QStringList list = {
        QString(), QStringLiteral("cosine"), QStringLiteral("dot_product"), QStringLiteral("l2_norm")
    };
    return list;
}

QVector<SearchMappingFieldRow> searchIndexPresetFields(const QString &presetKey) {
    QVector<SearchMappingFieldRow> rows;
    if (presetKey == QLatin1String("logs")) {
        SearchMappingFieldRow ts;
        ts.name = QStringLiteral("@timestamp");
        ts.type = QStringLiteral("date");
        ts.dateFormat = QStringLiteral("strict_date_optional_time||epoch_millis");
        rows.append(ts);

        SearchMappingFieldRow level;
        level.name = QStringLiteral("level");
        level.type = QStringLiteral("keyword");
        rows.append(level);

        SearchMappingFieldRow service;
        service.name = QStringLiteral("service");
        service.type = QStringLiteral("keyword");
        rows.append(service);

        SearchMappingFieldRow msg;
        msg.name = QStringLiteral("message");
        msg.type = QStringLiteral("text");
        msg.analyzer = QStringLiteral("standard");
        rows.append(msg);

        SearchMappingFieldRow hostIp;
        hostIp.name = QStringLiteral("host.ip");
        hostIp.type = QStringLiteral("ip");
        rows.append(hostIp);

        SearchMappingFieldRow traceId;
        traceId.name = QStringLiteral("trace_id");
        traceId.type = QStringLiteral("keyword");
        rows.append(traceId);
        return rows;
    }
    if (presetKey == QLatin1String("cn_search")) {
        SearchMappingFieldRow title;
        title.name = QStringLiteral("title");
        title.type = QStringLiteral("text");
        title.analyzer = QStringLiteral("ik_max_word");
        title.searchAnalyzer = QStringLiteral("ik_smart");
        title.addKeywordSubfield = true;
        rows.append(title);

        SearchMappingFieldRow content;
        content.name = QStringLiteral("content");
        content.type = QStringLiteral("text");
        content.analyzer = QStringLiteral("ik_max_word");
        content.searchAnalyzer = QStringLiteral("ik_smart");
        rows.append(content);

        SearchMappingFieldRow tags;
        tags.name = QStringLiteral("tags");
        tags.type = QStringLiteral("keyword");
        rows.append(tags);

        SearchMappingFieldRow status;
        status.name = QStringLiteral("status");
        status.type = QStringLiteral("keyword");
        rows.append(status);

        SearchMappingFieldRow createdAt;
        createdAt.name = QStringLiteral("created_at");
        createdAt.type = QStringLiteral("date");
        createdAt.dateFormat = QStringLiteral("yyyy-MM-dd HH:mm:ss||yyyy-MM-dd||epoch_millis");
        rows.append(createdAt);
        return rows;
    }

    // Default: "general"
    SearchMappingFieldRow title;
    title.name = QStringLiteral("title");
    title.type = QStringLiteral("text");
    title.analyzer = QStringLiteral("standard");
    title.addKeywordSubfield = true;
    rows.append(title);

    SearchMappingFieldRow status;
    status.name = QStringLiteral("status");
    status.type = QStringLiteral("keyword");
    rows.append(status);

    SearchMappingFieldRow createdAt;
    createdAt.name = QStringLiteral("created_at");
    createdAt.type = QStringLiteral("date");
    rows.append(createdAt);
    return rows;
}

QString summarizeSearchFieldRow(const SearchMappingFieldRow &row) {
    QStringList parts;
    const QString type = row.type.trimmed();
    if (type == QLatin1String("text") && !row.searchAnalyzer.trimmed().isEmpty())
        parts << (QStringLiteral("search:") + row.searchAnalyzer.trimmed());
    if (type == QLatin1String("date") && !row.dateFormat.trimmed().isEmpty())
        parts << QStringLiteral("fmt");
    if (type == QLatin1String("dense_vector")) {
        if (row.vectorDims > 0)
            parts << QStringLiteral("%1d").arg(row.vectorDims);
        if (!row.vectorSimilarity.trimmed().isEmpty())
            parts << row.vectorSimilarity.trimmed();
    }
    if ((type == QLatin1String("keyword") || (type == QLatin1String("text") && row.addKeywordSubfield)) &&
        row.ignoreAbove > 0)
        parts << QStringLiteral("max:%1").arg(row.ignoreAbove);
    if (!row.indexed && !isContainerType(type))
        parts << QStringLiteral("no-index");
    if (!row.docValues && type != QLatin1String("text") && !isContainerType(type))
        parts << QStringLiteral("no-dv");
    if (!row.nullValue.trimmed().isEmpty() && type != QLatin1String("text") && !isContainerType(type))
        parts << QStringLiteral("null");
    if (parts.isEmpty())
        return quesail::trText(QStringLiteral("属性"));
    return parts.join(QStringLiteral(", "));
}

QJsonObject buildSearchMappingProperties(const QVector<SearchMappingFieldRow> &rows, QString *errorOut) {
    QJsonObject root;
    QSet<QString> seenExact;
    for (const auto &row : rows) {
        const QString fullPath = row.name.trimmed();
        if (fullPath.isEmpty())
            continue;
        if (seenExact.contains(fullPath)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("存在重复字段：%1")).arg(fullPath);
            return {};
        }
        seenExact.insert(fullPath);

        const QStringList segments = fullPath.split(QLatin1Char('.'));
        for (const auto &seg : segments) {
            if (seg.trimmed().isEmpty()) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("字段路径无效：%1")).arg(fullPath);
                return {};
            }
        }
        const QJsonObject leaf = buildLeafDefinition(row);
        if (!insertNestedProperty(root, segments, 0, leaf, fullPath, errorOut))
            return {};
    }
    return root;
}

QJsonObject buildSearchCreateIndexBody(const SearchCreateIndexSpec &spec, QString *errorOut) {
    QJsonObject settings{
        {QStringLiteral("number_of_shards"), spec.shards},
        {QStringLiteral("number_of_replicas"), spec.replicas}
    };
    const QString refresh = spec.refreshInterval.trimmed();
    if (!refresh.isEmpty())
        settings.insert(QStringLiteral("refresh_interval"), refresh);

    QJsonObject body{{QStringLiteral("settings"), settings}};

    const QJsonObject props = buildSearchMappingProperties(spec.fields, errorOut);
    if (errorOut && !errorOut->isEmpty())
        return {};

    QJsonObject mappings;
    const QString dynamic = spec.dynamicPolicy.trimmed().toLower();
    if (dynamic == QLatin1String("true"))
        mappings.insert(QStringLiteral("dynamic"), true);
    else if (dynamic == QLatin1String("false"))
        mappings.insert(QStringLiteral("dynamic"), false);
    else if (dynamic == QLatin1String("strict"))
        mappings.insert(QStringLiteral("dynamic"), QStringLiteral("strict"));
    else if (!dynamic.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无效的 dynamic 策略：%1")).arg(spec.dynamicPolicy);
        return {};
    }
    if (!props.isEmpty())
        mappings.insert(QStringLiteral("properties"), props);
    if (!mappings.isEmpty())
        body.insert(QStringLiteral("mappings"), mappings);

    QJsonObject aliases;
    for (const auto &rawAlias : spec.aliases) {
        const QString alias = rawAlias.trimmed();
        if (alias.isEmpty())
            continue;
        if (!validAliasName(alias)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("初始别名名称无效：%1")).arg(alias);
            return {};
        }
        aliases.insert(alias, QJsonObject{});
    }
    if (!aliases.isEmpty())
        body.insert(QStringLiteral("aliases"), aliases);

    return body;
}

QJsonObject buildSearchDynamicSettingsBody(const SearchDynamicSettingsSpec &spec, QString *errorOut) {
    QJsonObject indexObj;
    if (spec.applyReplicas)
        indexObj.insert(QStringLiteral("number_of_replicas"), spec.replicas);

    const QString refresh = spec.refreshInterval.trimmed();
    if (!refresh.isEmpty())
        indexObj.insert(QStringLiteral("refresh_interval"), refresh);

    const QString maxWin = spec.maxResultWindow.trimmed();
    if (!maxWin.isEmpty()) {
        bool ok = false;
        const int value = maxWin.toInt(&ok);
        if (!ok || value <= 0) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("max_result_window 必须是正整数。"));
            return {};
        }
        indexObj.insert(QStringLiteral("max_result_window"), value);
    }

    const QString ro = spec.readOnlyAllowDelete.trimmed().toLower();
    if (ro == QLatin1String("true") || ro == QLatin1String("false")) {
        indexObj.insert(QStringLiteral("blocks"), QJsonObject{
            {QStringLiteral("read_only_allow_delete"), ro == QLatin1String("true")}
        });
    } else if (!ro.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无效的 read_only_allow_delete 选项。"));
        return {};
    }

    if (indexObj.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请至少设置一项动态索引参数，或切换到 JSON 设置标签页。"));
        return {};
    }
    return QJsonObject{{QStringLiteral("index"), indexObj}};
}

} // namespace quesail::searchui
