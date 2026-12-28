// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "schema_payload_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMetaObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QStyle>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QColor themeColor(const QString &primary, const QString &fallback) {
    QColor c(primary);
    return c.isValid() ? c : QColor(fallback);
}

QString formatLabel(SchemaPayloadFormat fmt) {
    switch (fmt) {
    case SchemaPayloadFormat::ProtobufSchema: return QStringLiteral("Protobuf (.proto)");
    case SchemaPayloadFormat::AvroSchema: return QStringLiteral("Avro (.avsc)");
    case SchemaPayloadFormat::ProtobufRaw: return QStringLiteral("Protobuf (原始字段)");
    case SchemaPayloadFormat::AvroOcf: return QStringLiteral("Avro OCF");
    case SchemaPayloadFormat::Cbor: return QStringLiteral("CBOR");
    case SchemaPayloadFormat::MsgPack: return QStringLiteral("MsgPack");
    case SchemaPayloadFormat::Utf8Json: return QStringLiteral("UTF-8 / JSON");
    case SchemaPayloadFormat::Auto: return QStringLiteral("自动检测");
    }
    return QStringLiteral("自动检测");
}

QByteArray parseHexOrBase64(const QString &text, bool isHex, QString &err) {
    if (!isHex) {
        const QByteArray bytes = QByteArray::fromBase64(text.trimmed().toLatin1());
        if (bytes.isEmpty() && !text.trimmed().isEmpty())
            err = quesail::trText(QStringLiteral("无法解析 Base64 数据"));
        return bytes;
    }
    QString cleaned;
    cleaned.reserve(text.size());
    for (int i = 0; i < int(text.size()); ++i) {
        const QChar ch = text.at(i);
        if (!ch.isSpace() && ch != QLatin1Char(':') && ch != QLatin1Char(',') && ch != QLatin1Char('-'))
            cleaned.append(ch);
    }
    if (cleaned.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) cleaned = cleaned.mid(2);
    if (cleaned.isEmpty() || (int(cleaned.size()) % 2) != 0) {
        err = quesail::trText(QStringLiteral("十六进制输入长度须为偶数且非空"));
        return {};
    }
    const QByteArray bytes = QByteArray::fromHex(cleaned.toLatin1());
    if (bytes.isEmpty()) err = quesail::trText(QStringLiteral("无法解析十六进制数据"));
    return bytes;
}

} // namespace

SchemaPayloadDialog::SchemaPayloadDialog(QWidget *parent) : QDialog(parent) {
    setObjectName(QStringLiteral("schemaPayloadDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("Schema 二进制载荷管理与解码")));
    resize(920, 680);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    auto *mainSplitter = new QSplitter(Qt::Horizontal, this);
    auto *leftPanel = new QWidget(mainSplitter);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);
    leftLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("已注册 Schema")), leftPanel));
    schemaList_ = new QListWidget(leftPanel);
    schemaList_->setObjectName(QStringLiteral("schemaPayloadList"));
    leftLayout->addWidget(schemaList_, 1);

    auto *listBtns = new QHBoxLayout();
    listBtns->setSpacing(4);
    addBtn_ = new Button(QStringLiteral("新建"), QStringLiteral("schemaAddBtn"), QuickActionIcon::Add, leftPanel);
    importBtn_ = new Button(QStringLiteral("导入文件"), QStringLiteral("schemaImportBtn"), QuickActionIcon::Import, leftPanel);
    removeBtn_ = new Button(QStringLiteral("移除"), QStringLiteral("schemaRemoveBtn"), QuickActionIcon::Remove, leftPanel);
    listBtns->addWidget(addBtn_); listBtns->addWidget(importBtn_); listBtns->addWidget(removeBtn_);
    leftLayout->addLayout(listBtns);

    auto *rightPanel = new QWidget(mainSplitter);
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);

    auto *editorGroup = new QGroupBox(quesail::trText(QStringLiteral("Schema 定义")), rightPanel);
    auto *editorLayout = new QVBoxLayout(editorGroup);
    editorLayout->setSpacing(6);
    auto *metaRow = new QHBoxLayout();
    metaRow->setSpacing(6);
    nameEdit_ = new TextInput(editorGroup);
    nameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("Schema 名称")));
    formatSelect_ = new Select(editorGroup);
    formatSelect_->addItem(formatLabel(SchemaPayloadFormat::ProtobufSchema), int(SchemaPayloadFormat::ProtobufSchema));
    formatSelect_->addItem(formatLabel(SchemaPayloadFormat::AvroSchema), int(SchemaPayloadFormat::AvroSchema));
    registryIdInput_ = new NumberInput(editorGroup);
    registryIdInput_->setRange(-1, 999999999);
    registryIdInput_->setValue(-1);
    registryIdInput_->setPrefix(quesail::trText(QStringLiteral("ID: ")));
    subjectEdit_ = new TextInput(editorGroup);
    subjectEdit_->setPlaceholderText(quesail::trText(QStringLiteral("Subject (可选)")));
    saveBtn_ = new Button(QStringLiteral("保存"), QStringLiteral("schemaSaveBtn"), QuickActionIcon::Save, editorGroup);
    metaRow->addWidget(nameEdit_, 2); metaRow->addWidget(formatSelect_, 1);
    metaRow->addWidget(registryIdInput_, 1); metaRow->addWidget(subjectEdit_, 2); metaRow->addWidget(saveBtn_);
    editorLayout->addLayout(metaRow);

    schemaSourceEdit_ = new QPlainTextEdit(editorGroup);
    schemaSourceEdit_->setObjectName(QStringLiteral("schemaSourceEdit"));
    schemaSourceEdit_->setProperty("i18nSkip", true);
    schemaSourceEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    schemaSourceEdit_->setPlaceholderText(QStringLiteral("syntax = \"proto3\";\nmessage Example { string id = 1; }"));
    editorLayout->addWidget(schemaSourceEdit_, 1);
    rightLayout->addWidget(editorGroup, 2);

    auto *regGroup = new QGroupBox(quesail::trText(QStringLiteral("从 Schema Registry 拉取")), rightPanel);
    auto *regRow = new QHBoxLayout(regGroup);
    regRow->setSpacing(6);
    registryKindSelect_ = new Select(regGroup);
    registryKindSelect_->addItem(QStringLiteral("Confluent"), int(SchemaRegistryKind::Confluent));
    registryKindSelect_->addItem(QStringLiteral("Apicurio"), int(SchemaRegistryKind::Apicurio));
    registryUrlEdit_ = new TextInput(regGroup);
    registryUrlEdit_->setPlaceholderText(QStringLiteral("http://localhost:8081"));
    fetchIdInput_ = new NumberInput(regGroup);
    fetchIdInput_->setRange(-1, 999999999);
    fetchIdInput_->setValue(-1);
    fetchIdInput_->setPrefix(quesail::trText(QStringLiteral("ID: ")));
    fetchSubjectEdit_ = new TextInput(regGroup);
    fetchSubjectEdit_->setPlaceholderText(quesail::trText(QStringLiteral("Subject / Artifact")));
    fetchBtn_ = new Button(QStringLiteral("拉取"), QStringLiteral("schemaFetchBtn"), QuickActionIcon::Refresh, regGroup);
    regRow->addWidget(registryKindSelect_); regRow->addWidget(registryUrlEdit_, 2);
    regRow->addWidget(fetchIdInput_); regRow->addWidget(fetchSubjectEdit_, 1); regRow->addWidget(fetchBtn_);
    rightLayout->addWidget(regGroup);

    mainSplitter->addWidget(leftPanel); mainSplitter->addWidget(rightPanel);
    mainSplitter->setStretchFactor(0, 1); mainSplitter->setStretchFactor(1, 3);
    root->addWidget(mainSplitter, 3);

    auto *testGroup = new QGroupBox(quesail::trText(QStringLiteral("实时解码测试")), this);
    auto *testLayout = new QVBoxLayout(testGroup);
    testLayout->setSpacing(6);
    auto *testBar = new QHBoxLayout();
    testBar->setSpacing(6);
    testInputModeSelect_ = new Select(testGroup);
    testInputModeSelect_->addItem(QStringLiteral("Hex"), true);
    testInputModeSelect_->addItem(QStringLiteral("Base64"), false);
    testFormatSelect_ = new Select(testGroup);
    const SchemaPayloadFormat fmts[] = {
        SchemaPayloadFormat::Auto, SchemaPayloadFormat::ProtobufSchema, SchemaPayloadFormat::AvroSchema,
        SchemaPayloadFormat::AvroOcf, SchemaPayloadFormat::Cbor, SchemaPayloadFormat::MsgPack,
        SchemaPayloadFormat::ProtobufRaw, SchemaPayloadFormat::Utf8Json
    };
    for (int i = 0; i < int(sizeof(fmts) / sizeof(fmts[0])); ++i)
        testFormatSelect_->addItem(formatLabel(fmts[i]), int(fmts[i]));
    decodeBtn_ = new Button(QStringLiteral("解码"), QStringLiteral("schemaDecodeBtn"), QuickActionIcon::Run, testGroup);
    testBar->addWidget(new QLabel(quesail::trText(QStringLiteral("输入编码")), testGroup));
    testBar->addWidget(testInputModeSelect_);
    testBar->addWidget(new QLabel(quesail::trText(QStringLiteral("目标格式")), testGroup));
    testBar->addWidget(testFormatSelect_);
    testBar->addStretch(); testBar->addWidget(decodeBtn_);
    testLayout->addLayout(testBar);

    auto *testSplitter = new QSplitter(Qt::Horizontal, testGroup);
    testInputEdit_ = new QPlainTextEdit(testSplitter);
    testInputEdit_->setProperty("i18nSkip", true);
    testInputEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    testInputEdit_->setPlaceholderText(quesail::trText(QStringLiteral("粘贴 Hex 或 Base64 字节")));
    testOutputEdit_ = new QPlainTextEdit(testSplitter);
    testOutputEdit_->setProperty("i18nSkip", true);
    testOutputEdit_->setReadOnly(true);
    testOutputEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    testOutputEdit_->setPlaceholderText(quesail::trText(QStringLiteral("解码结果 (JSON)")));
    testSplitter->addWidget(testInputEdit_); testSplitter->addWidget(testOutputEdit_);
    testLayout->addWidget(testSplitter, 1);
    root->addWidget(testGroup, 2);

    auto *footer = new QHBoxLayout();
    statusLabel_ = new QLabel(this);
    statusLabel_->setTextFormat(Qt::PlainText);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1); footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(schemaList_, &QListWidget::currentRowChanged, this, &SchemaPayloadDialog::onSchemaSelected);
    connect(addBtn_, &QToolButton::clicked, this, &SchemaPayloadDialog::onAddSchema);
    connect(importBtn_, &QToolButton::clicked, this, &SchemaPayloadDialog::onImportFile);
    connect(removeBtn_, &QToolButton::clicked, this, &SchemaPayloadDialog::onRemoveSchema);
    connect(saveBtn_, &QToolButton::clicked, this, &SchemaPayloadDialog::onSaveCurrent);
    connect(fetchBtn_, &QToolButton::clicked, this, &SchemaPayloadDialog::onFetchRegistry);
    connect(decodeBtn_, &QToolButton::clicked, this, &SchemaPayloadDialog::onRunTestDecode);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    applyPaletteFromTheme();
    reloadSchemaList();
}

SchemaPayloadDialog::~SchemaPayloadDialog() = default;

void SchemaPayloadDialog::setSamplePayload(const QByteArray &raw) {
    if (raw.isEmpty()) return;
    const bool isHex = testInputModeSelect_->currentData().toBool();
    testInputEdit_->setPlainText(isHex ? QString::fromLatin1(raw.toHex(' ').toUpper())
                                       : QString::fromLatin1(raw.toBase64()));
}

void SchemaPayloadDialog::refreshTheme() { applyPaletteFromTheme(); }

void SchemaPayloadDialog::applyPaletteFromTheme() {
    const auto spec = quesail::activeThemeSpec();
    QPalette pal;
    pal.setColor(QPalette::Base, themeColor(spec.editor.background, spec.colors.bgSurface));
    pal.setColor(QPalette::Text, themeColor(spec.editor.foreground, spec.colors.textPrimary));
    pal.setColor(QPalette::Highlight, themeColor(spec.editor.selectionBg, spec.colors.accent));
    pal.setColor(QPalette::HighlightedText, themeColor(spec.editor.selectionFg, spec.colors.textSelected));
    schemaSourceEdit_->setPalette(pal);
    testInputEdit_->setPalette(pal);
    testOutputEdit_->setPalette(pal);
}

void SchemaPayloadDialog::reloadSchemaList(const QString &selectName) {
    updatingForm_ = true;
    schemaList_->clear();
    const QVector<SchemaEntry> entries = SchemaPayloadRegistry::instance().list();
    int selectRow = -1;
    for (int i = 0; i < int(entries.size()); ++i) {
        const SchemaEntry &e = entries.at(i);
        const QString label = e.registryId >= 0 ? QStringLiteral("%1 [#%2]").arg(e.name).arg(e.registryId) : e.name;
        auto *item = new QListWidgetItem(label, schemaList_);
        item->setData(Qt::UserRole, e.name);
        if (!selectName.isEmpty() && e.name == selectName) selectRow = i;
    }
    updatingForm_ = false;
    if (selectRow >= 0) schemaList_->setCurrentRow(selectRow);
    else if (schemaList_->count() > 0) schemaList_->setCurrentRow(0);
    else clearEditor();
}

void SchemaPayloadDialog::populateEditor(const SchemaEntry &entry) {
    updatingForm_ = true;
    nameEdit_->setText(entry.name);
    const int idx = formatSelect_->findData(int(entry.format));
    if (idx >= 0) formatSelect_->setCurrentIndex(idx);
    registryIdInput_->setValue(entry.registryId);
    subjectEdit_->setText(entry.subject);
    schemaSourceEdit_->setPlainText(entry.sourceText);
    updatingForm_ = false;
}

void SchemaPayloadDialog::clearEditor() {
    updatingForm_ = true;
    nameEdit_->clear(); formatSelect_->setCurrentIndex(0);
    registryIdInput_->setValue(-1); subjectEdit_->clear(); schemaSourceEdit_->clear();
    updatingForm_ = false;
}

void SchemaPayloadDialog::setStatus(const QString &text, bool isError) {
    statusLabel_->setProperty("sqlSeverity", isError ? QStringLiteral("error") : QString());
    statusLabel_->setText(text);
    if (statusLabel_->style()) { statusLabel_->style()->unpolish(statusLabel_); statusLabel_->style()->polish(statusLabel_); }
}

void SchemaPayloadDialog::onSchemaSelected(int row) {
    if (updatingForm_ || row < 0 || row >= schemaList_->count()) return;
    SchemaEntry entry;
    if (SchemaPayloadRegistry::instance().findByName(schemaList_->item(row)->data(Qt::UserRole).toString(), entry))
        populateEditor(entry);
}

void SchemaPayloadDialog::onAddSchema() {
    clearEditor();
    nameEdit_->setFocus();
    setStatus(quesail::trText(QStringLiteral("请填写 Schema 名称与定义后点击保存")));
}

void SchemaPayloadDialog::onImportFile() {
    const QString path = QFileDialog::getOpenFileName(
        this, quesail::trText(QStringLiteral("导入 Schema 文件")), QString(),
        QStringLiteral("Schema Files (*.proto *.avsc *.json);;All Files (*)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setStatus(quesail::trText(QStringLiteral("无法读取文件: %1")).arg(file.errorString()), true); return;
    }
    const QByteArray bytes = file.read(kMaxSchemaRegistryResponseBytes + 1);
    if (int(bytes.size()) > kMaxSchemaRegistryResponseBytes) {
        setStatus(quesail::trText(QStringLiteral("文件超过 2 MiB 安全上限")), true); return;
    }
    const QFileInfo fi(path);
    SchemaEntry entry;
    entry.name = fi.completeBaseName();
    const QString ext = fi.suffix().toLower();
    entry.format = (ext == QLatin1String("avsc") || ext == QLatin1String("json"))
                       ? SchemaPayloadFormat::AvroSchema : SchemaPayloadFormat::ProtobufSchema;
    entry.sourceText = QString::fromUtf8(bytes);
    SchemaPayloadRegistry::instance().addOrUpdate(entry);
    reloadSchemaList(entry.name);
    setStatus(quesail::trText(QStringLiteral("已导入 Schema: %1")).arg(entry.name));
}

void SchemaPayloadDialog::onRemoveSchema() {
    QListWidgetItem *item = schemaList_->currentItem();
    if (!item) return;
    const QString name = item->data(Qt::UserRole).toString();
    SchemaPayloadRegistry::instance().remove(name);
    reloadSchemaList();
    setStatus(quesail::trText(QStringLiteral("已移除 Schema: %1")).arg(name));
}

void SchemaPayloadDialog::onSaveCurrent() {
    const QString name = nameEdit_->text().trimmed();
    if (name.isEmpty()) { setStatus(quesail::trText(QStringLiteral("Schema 名称不能为空")), true); return; }
    SchemaEntry entry;
    entry.name = name;
    entry.format = static_cast<SchemaPayloadFormat>(formatSelect_->currentData().toInt());
    entry.registryId = registryIdInput_->value();
    entry.subject = subjectEdit_->text().trimmed();
    entry.sourceText = schemaSourceEdit_->toPlainText();
    SchemaPayloadRegistry::instance().addOrUpdate(entry);
    reloadSchemaList(entry.name);
    setStatus(quesail::trText(QStringLiteral("已保存 Schema: %1")).arg(entry.name));
}

void SchemaPayloadDialog::onFetchRegistry() {
    if (fetching_) return;
    const auto kind = static_cast<SchemaRegistryKind>(registryKindSelect_->currentData().toInt());
    const QString url = registryUrlEdit_->text().trimmed();
    if (url.isEmpty()) { setStatus(quesail::trText(QStringLiteral("请输入 Schema Registry 地址")), true); return; }
    const int schemaId = fetchIdInput_->value();
    const QString subject = fetchSubjectEdit_->text().trimmed();
    fetching_ = true; fetchBtn_->setEnabled(false);
    setStatus(quesail::trText(QStringLiteral("正在从 Registry 拉取 Schema")));

    QPointer<SchemaPayloadDialog> guard(this);
    QThread *worker = QThread::create([guard, kind, url, schemaId, subject]() {
        SchemaRegistryFetchResult res;
        try {
            res = fetchSchemaFromRegistry(kind, url, schemaId, subject);
        } catch (const std::exception &ex) {
            res.ok = false;
            res.error = QString::fromUtf8(ex.what());
        } catch (...) {
            res.ok = false;
            res.error = QStringLiteral("Schema Registry fetch failed");
        }
        if (!guard) return;
        QMetaObject::invokeMethod(guard, [guard, res]() {
            if (!guard) return;
            guard->fetching_ = false; guard->fetchBtn_->setEnabled(true);
            if (!res.ok) { guard->setStatus(res.error, true); return; }
            SchemaEntry e;
            e.name = !res.subject.isEmpty() ? res.subject : QStringLiteral("registry_%1").arg(res.schemaId);
            e.format = res.format; e.registryId = res.schemaId; e.subject = res.subject; e.sourceText = res.schemaText;
            guard->populateEditor(e);
            guard->setStatus(quesail::trText(QStringLiteral("拉取成功，点击保存即可注册")));
        }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void SchemaPayloadDialog::onRunTestDecode() {
    QString parseErr;
    const QByteArray raw = parseHexOrBase64(testInputEdit_->toPlainText(), testInputModeSelect_->currentData().toBool(), parseErr);
    if (!parseErr.isEmpty()) { setStatus(parseErr, true); return; }
    SchemaDecodeRequest req;
    req.format = static_cast<SchemaPayloadFormat>(testFormatSelect_->currentData().toInt());
    if (req.format == SchemaPayloadFormat::ProtobufSchema || req.format == SchemaPayloadFormat::AvroSchema) {
        req.inlineSchema = schemaSourceEdit_->toPlainText();
        req.schemaName = nameEdit_->text().trimmed();
    }
    const SchemaDecodeResult res = decodeBinaryPayloadWithSchema(raw, req);
    if (!res.ok) { testOutputEdit_->clear(); setStatus(res.error, true); return; }
    testOutputEdit_->setPlainText(res.jsonText);
    setStatus(quesail::trText(QStringLiteral("解码成功 (%1)%2"))
                  .arg(res.format, res.truncated ? quesail::trText(QStringLiteral(" [已截断]")) : QString()));
}

} // namespace quesail::ui
