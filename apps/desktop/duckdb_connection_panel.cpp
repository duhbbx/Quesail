// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "duckdb_connection_panel.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QVBoxLayout>

DuckDbConnectionPanel::DuckDbConnectionPanel(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);

    inMemory_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("内存数据库 (:memory:)")), this);
    motherDuck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("MotherDuck 云端连接 (md:)")), this);
    encrypted_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用 DuckDB 文件加密（密钥在常规页填写）")), this);
    memoryLimit_ = new quesail::ui::TextInput(this);
    memoryLimit_->setPlaceholderText(quesail::trText(QStringLiteral("留空自动（例如 4GB、512MiB）")));

    threads_ = new quesail::ui::NumberInput(this);
    threads_->setRange(0, 256);
    threads_->setSpecialValueText(quesail::trText(QStringLiteral("自动")));

    auto *tempRow = new QHBoxLayout();
    tempDirectory_ = new quesail::ui::TextInput(this);
    tempDirectory_->setPlaceholderText(quesail::trText(QStringLiteral("留空使用默认溢出临时目录")));
    tempDirBrowse_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), this);
    tempRow->addWidget(tempDirectory_, 1);
    tempRow->addWidget(tempDirBrowse_);

    preserveInsertionOrder_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("保持插入顺序 (preserve_insertion_order)")), this);
    preserveInsertionOrder_->setChecked(true);
    autoLoadExtensions_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("自动加载已安装扩展 (autoload)")), this);
    autoLoadExtensions_->setChecked(true);
    autoInstallExtensions_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("允许自动安装官方扩展 (autoinstall)")), this);
    allowUnsignedExtensions_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("允许加载未签名扩展 (allow_unsigned)")), this);

    preloadExtensions_ = new QPlainTextEdit(this);
    preloadExtensions_->setMaximumHeight(56);
    preloadExtensions_->setPlaceholderText(quesail::trText(QStringLiteral("每行一个扩展名（例如 httpfs、spatial、parquet）")));

    attachedDbs_ = new QPlainTextEdit(this);
    attachedDbs_->setMaximumHeight(64);
    attachedDbs_->setPlaceholderText(quesail::trText(QStringLiteral("每行一个：alias=/path/to/file.duckdb（末尾可加 :ro）")));

    form->addRow(QString(), inMemory_);
    form->addRow(QString(), motherDuck_);
    form->addRow(QString(), encrypted_);
    form->addRow(quesail::trText(QStringLiteral("内存上限 (memory_limit)")), memoryLimit_);
    form->addRow(quesail::trText(QStringLiteral("线程数 (threads)")), threads_);
    form->addRow(quesail::trText(QStringLiteral("临时目录 (temp_directory)")), tempRow);
    form->addRow(QString(), preserveInsertionOrder_);
    form->addRow(QString(), autoLoadExtensions_);
    form->addRow(QString(), autoInstallExtensions_);
    form->addRow(QString(), allowUnsignedExtensions_);
    form->addRow(quesail::trText(QStringLiteral("启动预加载扩展")), preloadExtensions_);
    form->addRow(quesail::trText(QStringLiteral("附加数据库 (ATTACH)")), attachedDbs_);
    root->addLayout(form);

    auto notify = [this] { if (onChanged) onChanged(); };
    connect(inMemory_, &QCheckBox::toggled, this, [this, notify](bool checked) {
        if (checked) {
            const QSignalBlocker b1(motherDuck_);
            const QSignalBlocker b2(encrypted_);
            motherDuck_->setChecked(false);
            encrypted_->setChecked(false);
        }
        notify();
    });
    connect(motherDuck_, &QCheckBox::toggled, this, [this, notify](bool checked) {
        if (checked) {
            const QSignalBlocker b1(inMemory_);
            const QSignalBlocker b2(encrypted_);
            inMemory_->setChecked(false);
            encrypted_->setChecked(false);
        }
        notify();
    });
    connect(encrypted_, &QCheckBox::toggled, this, [this, notify](bool checked) {
        if (checked) {
            const QSignalBlocker b1(inMemory_);
            const QSignalBlocker b2(motherDuck_);
            inMemory_->setChecked(false);
            motherDuck_->setChecked(false);
        }
        notify();
    });
    connect(memoryLimit_, &QLineEdit::textChanged, this, [notify] { notify(); });
    connect(threads_, QOverload<int>::of(&QSpinBox::valueChanged), this, [notify] { notify(); });
    connect(tempDirectory_, &QLineEdit::textChanged, this, [notify] { notify(); });
    connect(preserveInsertionOrder_, &QCheckBox::toggled, this, [notify] { notify(); });
    connect(autoLoadExtensions_, &QCheckBox::toggled, this, [notify] { notify(); });
    connect(autoInstallExtensions_, &QCheckBox::toggled, this, [notify] { notify(); });
    connect(allowUnsignedExtensions_, &QCheckBox::toggled, this, [notify] { notify(); });
    connect(preloadExtensions_, &QPlainTextEdit::textChanged, this, [notify] { notify(); });
    connect(attachedDbs_, &QPlainTextEdit::textChanged, this, [notify] { notify(); });
    connect(tempDirBrowse_, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(
            this, quesail::trText(QStringLiteral("选择 DuckDB 临时目录")),
            tempDirectory_->text());
        if (!dir.isEmpty())
            tempDirectory_->setText(dir);
    });
}

void DuckDbConnectionPanel::load(const quesail::DuckDbConnectionOptions &opt) {
    {
        const QSignalBlocker bMem(inMemory_);
        const QSignalBlocker bMd(motherDuck_);
        const QSignalBlocker bEnc(encrypted_);
        const bool md = opt.motherDuck;
        const bool mem = !md && opt.inMemory;
        const bool enc = !md && !mem && opt.encrypted;
        inMemory_->setChecked(mem);
        motherDuck_->setChecked(md);
        encrypted_->setChecked(enc);
    }
    memoryLimit_->setText(opt.memoryLimit);
    threads_->setValue(opt.threads);
    tempDirectory_->setText(opt.tempDirectory);
    preserveInsertionOrder_->setChecked(opt.preserveInsertionOrder);
    autoLoadExtensions_->setChecked(opt.autoLoadExtensions);
    autoInstallExtensions_->setChecked(opt.autoInstallExtensions);
    allowUnsignedExtensions_->setChecked(opt.allowUnsignedExtensions);
    preloadExtensions_->setPlainText(opt.preloadExtensions.join(QLatin1Char('\n')));

    QStringList attachLines;
    for (int i = 0; i < int(opt.attachedDatabases.size()); ++i)
        attachLines << (opt.attachedDatabases.at(i).first + QLatin1Char('=') + opt.attachedDatabases.at(i).second);
    attachedDbs_->setPlainText(attachLines.join(QLatin1Char('\n')));
}

void DuckDbConnectionPanel::apply(quesail::DuckDbConnectionOptions &opt) const {
    opt.inMemory = inMemory_->isChecked();
    opt.motherDuck = motherDuck_->isChecked();
    opt.encrypted = encrypted_->isChecked();
    opt.memoryLimit = memoryLimit_->text().trimmed();
    opt.threads = threads_->value();
    opt.tempDirectory = tempDirectory_->text().trimmed();
    opt.preserveInsertionOrder = preserveInsertionOrder_->isChecked();
    opt.autoLoadExtensions = autoLoadExtensions_->isChecked();
    opt.autoInstallExtensions = autoInstallExtensions_->isChecked();
    opt.allowUnsignedExtensions = allowUnsignedExtensions_->isChecked();

    opt.preloadExtensions.clear();
    const QStringList extLines = preloadExtensions_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (int i = 0; i < int(extLines.size()) && int(opt.preloadExtensions.size()) < 16; ++i) {
        const QString name = extLines.at(i).trimmed();
        if (!name.isEmpty())
            opt.preloadExtensions.push_back(name);
    }

    opt.attachedDatabases.clear();
    const QStringList attachLines = attachedDbs_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (int i = 0; i < int(attachLines.size()) && int(opt.attachedDatabases.size()) < 16; ++i) {
        const QString line = attachLines.at(i).trimmed();
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq > 0) {
            const QString alias = line.left(eq).trimmed();
            const QString path = line.mid(eq + 1).trimmed();
            if (!alias.isEmpty() && !path.isEmpty())
                opt.attachedDatabases.push_back(qMakePair(alias, path));
        }
    }
}

bool DuckDbConnectionPanel::inMemory() const {
    return inMemory_ && inMemory_->isChecked();
}

bool DuckDbConnectionPanel::motherDuck() const {
    return motherDuck_ && motherDuck_->isChecked();
}

bool DuckDbConnectionPanel::encrypted() const {
    return encrypted_ && encrypted_->isChecked();
}
