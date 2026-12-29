// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tair_browser_helpers.hpp"

#include "components.hpp"
#include "json_code_view.hpp"
#include "quesail/i18n.hpp"
#include "quesail/tair_support.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVector>

namespace quesail::ui::tair {

namespace {

struct CreateTypeEntry {
    QString label;
    quesail::RedisEditKind kind;
    bool needsField = false;
    bool needsScore = false;
    bool needsTtl = false;
    bool isJson = false;
    bool isNonNegIntOffset = false;
    bool isMultiDimScore = false;
    QString fieldLabel;
    QString valueLabel;
    QString valuePlaceholder;
};

QVector<CreateTypeEntry> createEntries(bool isTairConnection) {
    QVector<CreateTypeEntry> stdEntries{
        {QStringLiteral("String"), quesail::RedisEditKind::String, false, false, false, false, false, false,
         {}, QStringLiteral("初始值"), {}},
        {QStringLiteral("Hash"), quesail::RedisEditKind::HashField, true, false, false, false, false, false,
         QStringLiteral("字段"), QStringLiteral("初始值"), {}},
        {QStringLiteral("List"), quesail::RedisEditKind::ListItem, false, false, false, false, false, false,
         {}, QStringLiteral("初始值"), {}},
        {QStringLiteral("Set"), quesail::RedisEditKind::SetMember, false, false, false, false, false, false,
         {}, QStringLiteral("初始成员"), {}},
        {QStringLiteral("ZSet"), quesail::RedisEditKind::SortedMember, false, true, false, false, false, false,
         {}, QStringLiteral("初始成员"), {}},
        {QStringLiteral("Stream"), quesail::RedisEditKind::StreamEntry, true, false, false, false, false, false,
         QStringLiteral("字段"), QStringLiteral("初始值"), {}},
    };
    QVector<CreateTypeEntry> tairEntries{
        {QStringLiteral("TairString"), quesail::RedisEditKind::TairString, false, false, true, false, false, false,
         {}, QStringLiteral("初始值"), {}},
        {QStringLiteral("TairHash"), quesail::RedisEditKind::TairHashField, true, false, true, false, false, false,
         QStringLiteral("字段"), QStringLiteral("初始值"), {}},
        {QStringLiteral("TairZset"), quesail::RedisEditKind::TairZsetMember, false, true, false, false, false, true,
         {}, QStringLiteral("初始成员"), {}},
        {QStringLiteral("TairDoc"), quesail::RedisEditKind::TairDoc, false, false, false, true, false, false,
         {}, QStringLiteral("JSON 文档"), QStringLiteral("{\"key\": \"value\"}")},
        {QStringLiteral("TairGIS"), quesail::RedisEditKind::TairGisField, true, false, false, false, false, false,
         QStringLiteral("字段"), QStringLiteral("WKT 几何"), QStringLiteral("POINT(116.4 39.9)")},
        {QStringLiteral("TairBloom"), quesail::RedisEditKind::TairBloomItem, false, false, false, false, false, false,
         {}, QStringLiteral("初始元素"), {}},
        {QStringLiteral("TairRoaring"), quesail::RedisEditKind::TairRoaringBit, true, false, false, false, true, false,
         QStringLiteral("位偏移量"), QStringLiteral("初始值"), QStringLiteral("1")},
        {QStringLiteral("TairCpc"), quesail::RedisEditKind::TairCpcItem, false, false, false, false, false, false,
         {}, QStringLiteral("初始元素"), {}},
    };
    QVector<CreateTypeEntry> all = stdEntries;
    Q_UNUSED(isTairConnection);
    for (int i = 0; i < int(tairEntries.size()); ++i)
        all.append(tairEntries.at(i));
    return all;
}

bool isValidJsonOrEmpty(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return false;
    QJsonParseError err;
    QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    return err.error == QJsonParseError::NoError;
}

} // namespace

bool promptCreateRedisOrTairKey(QWidget *parent,
                                bool isTairConnection,
                                quesail::RedisOperationRequest *outRequest) {
    if (!outRequest)
        return false;
    const auto entries = createEntries(isTairConnection);
    quesail::ui::Dialog dialog(parent);
    dialog.setWindowTitle(isTairConnection ? QStringLiteral("新建 Tair / Redis 键")
                                           : QStringLiteral("新建 Redis 键"));
    dialog.resize(520, 380);
    auto *form = new QFormLayout(&dialog);

    auto *key = new quesail::ui::TextInput;
    key->setObjectName(QStringLiteral("redisCreateKeyName"));
    key->setMaxLength(1024);

    auto *type = new quesail::ui::Select;
    for (int i = 0; i < int(entries.size()); ++i)
        type->addItem(entries.at(i).label, int(entries.at(i).kind));

    auto *field = new quesail::ui::TextInput;
    auto *score = new quesail::ui::TextInput;
    score->setPlaceholderText(QStringLiteral("如 1.5 或 10#20"));
    auto *ttl = new quesail::ui::NumberInput;
    ttl->setRange(0, 365 * 24 * 60 * 60);
    ttl->setSpecialValueText(QStringLiteral("永久"));
    ttl->setValue(0);

    auto *value = new quesail::ui::JsonCodeEdit;
    value->setJsonFeaturesEnabled(true);

    auto *hint = new QLabel;
    hint->setWordWrap(true);

    form->addRow(QStringLiteral("键名"), key);
    form->addRow(QStringLiteral("类型"), type);
    form->addRow(QStringLiteral("字段"), field);
    form->addRow(QStringLiteral("分数"), score);
    form->addRow(QStringLiteral("过期秒数"), ttl);
    form->addRow(QStringLiteral("初始值"), value);
    form->addRow(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);

    const auto setRowVisible = [&](QWidget *w, bool visible) {
        if (auto *lbl = form->labelForField(w))
            lbl->setVisible(visible);
        w->setVisible(visible);
    };

    const auto refresh = [&] {
        const int idx = qBound(0, type->currentIndex(), int(entries.size()) - 1);
        const auto &e = entries.at(idx);
        setRowVisible(field, e.needsField);
        if (auto *lbl = qobject_cast<QLabel *>(form->labelForField(field)))
            lbl->setText(e.fieldLabel.isEmpty() ? QStringLiteral("字段") : e.fieldLabel);
        setRowVisible(score, e.needsScore);
        if (auto *lbl = qobject_cast<QLabel *>(form->labelForField(score)))
            lbl->setText(e.isMultiDimScore ? QStringLiteral("多维分数") : QStringLiteral("分数"));
        setRowVisible(ttl, e.needsTtl);
        if (auto *lbl = qobject_cast<QLabel *>(form->labelForField(ttl)))
            lbl->setText(e.kind == quesail::RedisEditKind::TairHashField
                             ? QStringLiteral("字段 TTL (秒)")
                             : QStringLiteral("过期秒数"));
        const bool showValue = !e.isNonNegIntOffset;
        setRowVisible(value, showValue);
        if (auto *lbl = qobject_cast<QLabel *>(form->labelForField(value)))
            lbl->setText(e.valueLabel.isEmpty() ? QStringLiteral("初始值") : e.valueLabel);
        value->setPlaceholderText(e.valuePlaceholder);

        bool scoreOk = true;
        if (e.needsScore) {
            if (e.isMultiDimScore) {
                scoreOk = quesail::isValidTairZsetScore(score->text());
            } else {
                score->text().toDouble(&scoreOk);
            }
        }
        bool offsetOk = true;
        if (e.isNonNegIntOffset) {
            bool ok = false;
            const qlonglong off = field->text().trimmed().toLongLong(&ok);
            offsetOk = ok && off >= 0;
        }
        bool jsonOk = !e.isJson || isValidJsonOrEmpty(value->toPlainText());

        if (e.isMultiDimScore)
            hint->setText(QStringLiteral("支持单维或多维分数（用 # 分隔，如 10#20.5）。"));
        else if (e.isJson)
            hint->setText(jsonOk ? QStringLiteral("JSON 格式有效。") : QStringLiteral("请输入合法的 JSON 文档。"));
        else if (e.kind == quesail::RedisEditKind::TairHashField)
            hint->setText(QStringLiteral("TairHash 支持为单个字段独立设置过期时间（0 表示永久）。"));
        else if (e.isNonNegIntOffset)
            hint->setText(QStringLiteral("请输入非负整数位偏移量，将置为 1。"));
        else
            hint->clear();
        hint->setVisible(!hint->text().isEmpty());

        buttons->button(QDialogButtonBox::Save)->setEnabled(
            !key->text().isEmpty() &&
            (!e.needsField || !field->text().isEmpty()) &&
            scoreOk && offsetOk && jsonOk);
    };

    QObject::connect(type, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, refresh);
    QObject::connect(key, &QLineEdit::textChanged, &dialog, refresh);
    QObject::connect(field, &QLineEdit::textChanged, &dialog, refresh);
    QObject::connect(score, &QLineEdit::textChanged, &dialog, refresh);
    QObject::connect(value, &QPlainTextEdit::textChanged, &dialog, refresh);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    refresh();
    if (dialog.exec() != QDialog::Accepted)
        return false;

    const auto &e = entries.at(qBound(0, type->currentIndex(), int(entries.size()) - 1));
    *outRequest = {};
    outRequest->operation = quesail::RedisOperation::Create;
    outRequest->editKind = e.kind;
    outRequest->keys = {key->text().toUtf8()};
    outRequest->field = field->text().trimmed().toUtf8();
    outRequest->value = e.isNonNegIntOffset ? QByteArrayLiteral("1") : value->toPlainText().toUtf8();
    outRequest->score = score->text().trimmed().toUtf8();
    outRequest->fieldTtlSeconds = e.needsTtl ? qint64(ttl->value()) : 0;
    return true;
}

bool configureTairEditForm(const QString &selectedType,
                           QFormLayout *form,
                           quesail::RedisOperationRequest *change,
                           quesail::ui::TextInput *field,
                           quesail::ui::TextInput *score,
                           quesail::ui::JsonCodeEdit *value,
                           quesail::ui::NumberInput *extraTtl,
                           quesail::ui::NumberInput *extraVer) {
    const auto kindOpt = quesail::tairEditKindForRawType(selectedType);
    if (!kindOpt || !form || !change || !field || !score || !value || !extraTtl || !extraVer)
        return false;
    change->editKind = *kindOpt;
    extraTtl->setRange(0, 365 * 24 * 60 * 60);
    extraTtl->setSpecialValueText(QStringLiteral("保持 / 永久"));
    extraTtl->setValue(0);
    extraVer->setRange(-1, 2147483647);
    extraVer->setSpecialValueText(QStringLiteral("不校验"));
    extraVer->setValue(-1);

    switch (*kindOpt) {
    case quesail::RedisEditKind::TairString:
        form->addRow(QStringLiteral("新过期秒数"), extraTtl);
        extraTtl->show();
        form->addRow(QStringLiteral("CAS 版本"), extraVer);
        extraVer->show();
        value->setPlaceholderText(QStringLiteral("输入新的 TairString 值"));
        form->addRow(QStringLiteral("新值"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairHashField:
        form->addRow(QStringLiteral("字段"), field);
        field->show();
        form->addRow(QStringLiteral("字段 TTL (秒)"), extraTtl);
        extraTtl->show();
        value->setPlaceholderText(QStringLiteral("输入字段值"));
        form->addRow(QStringLiteral("新值"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairZsetMember:
        score->setPlaceholderText(QStringLiteral("如 1.5 或 10#20"));
        form->addRow(QStringLiteral("多维 Score"), score);
        score->show();
        value->setPlaceholderText(QStringLiteral("输入成员"));
        form->addRow(QStringLiteral("添加或更新成员"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairDoc:
        value->setPlaceholderText(QStringLiteral("{\"key\": \"value\"}"));
        form->addRow(QStringLiteral("JSON 文档"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairGisField:
        form->addRow(QStringLiteral("字段"), field);
        field->show();
        value->setPlaceholderText(QStringLiteral("POINT(116.4 39.9)"));
        form->addRow(QStringLiteral("WKT 几何"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairBloomItem:
        value->setPlaceholderText(QStringLiteral("输入要添加的元素"));
        form->addRow(QStringLiteral("添加元素"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairRoaringBit:
        field->setPlaceholderText(QStringLiteral("非负整数偏移量"));
        form->addRow(QStringLiteral("位偏移量"), field);
        field->show();
        value->setPlaceholderText(QStringLiteral("0 或 1（默认 1）"));
        form->addRow(QStringLiteral("位值"), value);
        value->show();
        return true;
    case quesail::RedisEditKind::TairCpcItem:
        value->setPlaceholderText(QStringLiteral("输入要统计的元素"));
        form->addRow(QStringLiteral("添加元素"), value);
        value->show();
        return true;
    default:
        return false;
    }
}

bool isTairScoreEditable(const QString &selectedType) {
    return selectedType.compare(QLatin1String("tairzset_"), Qt::CaseInsensitive) == 0;
}

bool isTairRemovableType(const QString &selectedType) {
    return quesail::isTairMemberRemovableType(selectedType);
}

bool isMemberInspectableType(const QString &selectedType) {
    return selectedType == QLatin1String("zset") || selectedType == QLatin1String("hash") ||
           selectedType == QLatin1String("set") || selectedType == QLatin1String("list") ||
           quesail::isTairMemberRemovableType(selectedType);
}

bool isScoreAddableType(const QString &selectedType) {
    return selectedType == QLatin1String("zset") || isTairScoreEditable(selectedType);
}

bool validateScoreForType(const QString &selectedType, const QString &scoreText) {
    if (isTairScoreEditable(selectedType))
        return quesail::isValidTairZsetScore(scoreText);
    bool ok = false;
    scoreText.toDouble(&ok);
    return ok;
}

quesail::RedisEditKind editKindForMemberType(const QString &selectedType) {
    if (const auto tairKind = quesail::tairEditKindForRawType(selectedType))
        return *tairKind;
    if (selectedType == QLatin1String("hash"))
        return quesail::RedisEditKind::HashField;
    if (selectedType == QLatin1String("set"))
        return quesail::RedisEditKind::SetMember;
    return quesail::RedisEditKind::SortedMember;
}

} // namespace quesail::ui::tair
